#include "engine/renderer/geometry/layered_impostor.h"
#include "engine/renderer/geometry/geometry_inventory.h"
#include "engine/assets/asset_database.h"
#include "engine/scene/geometry_fixture.h"
#include "engine/platform/png.h"
#include "engine/platform/image.h"
#include "tests/support/environment.h"
#include "engine/renderer/geometry/virtual_geometry.h"
#include "engine/assets/virtual_geometry_product.h"
#include "thirdparty/meshoptimizer/src/meshoptimizer.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/geometry/render_resources.h"
#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "tests/support/mesh_grid.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numeric>
#include <span>

namespace {
using namespace tajs;
using test::require;
using renderer::Stage;

constexpr unsigned width = 384, height = 256;
constexpr unsigned samples = 15;

scene::RenderWorldSnapshot textured_grid() {
    auto world = test::world();
    // A single instance spans the entire viewport. Only cluster bounds can reject outer tiles.
    world.camera.position = {0, 0, -7};
    auto& row = world.sections.emplace_back(test::section(12));
    auto  mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-8, -8, -.125F};
    mesh->max = {8, 8, .125F};
    mesh->texcoord_mask = 1;
    constexpr unsigned n = 128;
    for (unsigned y = 0; y <= n; ++y) {
        for (unsigned x = 0; x <= n; ++x) {
            float const u = float(x) / n, v = float(y) / n;
            float const z = .125F * std::sin(32 * u) * std::cos(32 * v);
            mesh->vertices.push_back(
                {.position = {16 * u - 8, 16 * v - 8, z}, .normal = {0, 0, -1}, .uv = {u, v}, .tangent = {1, 0, 0, -1}});
            if (x != n && y != n) {
                unsigned const i = y * (n + 1) + x;
                mesh->indices.insert(mesh->indices.end(), {i, i + n + 1, i + 1, i + 1, i + n + 1, i + n + 2});
            }
        }
    }
    row.mesh = mesh;
    row.bounds = test::bounds(row);
    row.material.double_sided = true;
    row.material.base_color = {1, 1, 1};
    // Uncompressed BGRA TGA. The only source of red/green variation is the sampled UV.
    auto               image = std::make_shared<assets::ImageAsset>();
    constexpr unsigned side = 32;
    image->encoded.resize(18);
    image->encoded[2] = 2;
    image->encoded[12] = image->encoded[14] = side;
    image->encoded[16] = 32;
    image->encoded[17] = 0x28;
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side; ++x) {
            bool const red = (x + y) % 2 == 0;
            image->encoded.insert(image->encoded.end(), {20, std::uint8_t(red ? 20 : 240), std::uint8_t(red ? 240 : 20), 255});
        }
    }
    row.material.base_color_texture.image = image;
    return world;
}

// Pre-cull index locality, independent of the adapter's actual cache policy. Compare
// identical consecutive 64-triangle windows, including vertices shared across windows anew.
double vertices_per_block(assets::MeshAsset const& mesh) {
    constexpr unsigned       block = 64 * 3;
    std::vector<std::size_t> seen(mesh.vertices.size());
    std::size_t              unique = 0;
    for (std::size_t i = 0; i < mesh.indices.size(); ++i) {
        auto& stamp = seen.at(mesh.indices[i]);
        if (stamp != 1 + i / block) {
            stamp = 1 + i / block;
            ++unique;
        }
    }
    return double(unique) / double(mesh.indices.size() / block);
}

double relative_rgb_error(platform::LinearImage const& image, platform::LinearImage const& reference) {
    require(image.pixels.size() == width * height * 4 && reference.pixels.size() == image.pixels.size(), "Unexpected radiance dimensions.");
    double difference = 0, energy = 0;
    bool   red = false, green = false;
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        red |= image.pixels[i] > 2 * image.pixels[i + 1];
        green |= image.pixels[i + 1] > 2 * image.pixels[i];
        for (unsigned c = 0; c < 3; ++c) {
            double const ref = reference.pixels[i + c];
            double const delta = image.pixels[i + c] - ref;
            difference += delta * delta;
            energy += ref * ref;
        }
    }
    require(red && green && energy > 0 && std::isfinite(difference), "Missing checker texture or invalid linear radiance.");
    return std::sqrt(difference / energy);
}

using Series = std::array<double, samples>;

double median(Series values) {
    std::ranges::sort(values);
    return values[samples / 2];
}

// Bake the actual mesh's orthographic coverage, then share the cutouts
// across placements. No view-dependent shading is stored in the bake.
TEST(RendererGeometryComparisonGpu, FoliageImpostorQualification) {
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps)
        GTEST_SKIP() << "Direct queue timestamps are required.";
    auto leaves = std::make_shared<assets::MeshAsset>();
    leaves->min = {-1, -1, -.4F};
    leaves->max = {1, 1, .4F};
    constexpr unsigned leaf_count = 192;
    for (unsigned leaf = 0; leaf < leaf_count; ++leaf) {
        float const a = 2.399963F * float(leaf);
        float const r = .77F * std::sqrt((float(leaf) + .5F) / float(leaf_count));
        float const x = r * std::cos(a), y = r * std::sin(a), z = .34F * std::sin(7.F * a);
        float const c = std::cos(a * 3), s = std::sin(a * 3);
        auto const  first = static_cast<unsigned>(leaves->vertices.size());
        for (unsigned i = 0; i < 8; ++i) {
            float const u = .15F * std::cos(float(i) * .78539816F), v = .053F * std::sin(float(i) * .78539816F);
            leaves->vertices.push_back({.position = {x + c * u - s * v, y + s * u + c * v, z},
                                        .normal = {.28F * c, .28F * s, -.96F},
                                        .uv = {0, 0},
                                        .tangent = {1, 0, 0, -1}});
            if (i >= 2)
                leaves->indices.insert(leaves->indices.end(), {first, first + i, first + i - 1});
        }
    }
    renderer::FrameOptions options{.technique = renderer::Technique::Off, .ambient_occlusion = false};
    options.gpu_occlusion_culling = false;
    auto plant = test::section(27);
    plant.mesh = leaves;
    plant.material.double_sided = true;
    plant.material.base_color = {.06F, .58F, .08F};
    auto const          source = plant;
    test::TestDirectory evidence;
    for (unsigned layers : {1U, 4U, 8U}) {
        plant = source;
        constexpr unsigned        side = 256;
        renderer::LayeredImpostor atlas(side, layers);
        renderer::Renderer        bake(device, test::shader_assets());
        bake.resize(side, side);
        auto bake_options = options;
        bake_options.capture_guides = true;
        for (unsigned layer = 0; layer < layers; ++layer) {
            auto slice = std::make_shared<assets::MeshAsset>();
            slice->vertices = leaves->vertices;
            slice->min = leaves->min;
            slice->max = leaves->max;
            float depth = 0;
            for (size_t i = 0; i < leaves->indices.size(); i += 3) {
                float const z = leaves->vertices[leaves->indices[i]].position.z;
                if (unsigned((z + .4F) / .8F * float(layers)) != layer)
                    continue;
                slice->indices.insert(slice->indices.end(), leaves->indices.begin() + i, leaves->indices.begin() + i + 3);
                depth += z;
            }
            ASSERT_FALSE(slice->indices.empty());
            auto world = test::world();
            world.sections = {plant};
            world.sections.front().mesh = slice;
            world.sections.front().bounds = test::bounds(world.sections.front());
            world.camera.position = {0, 0, -3};
            world.camera.projection_kind = scene::CameraProjection::Orthographic;
            world.camera.orthographic_width_m = world.camera.orthographic_height_m = 2;
            test::publish(bake, world, false);
            bake.draw(world.camera, bake_options);
            auto const ids = bake.capture_surface_ids();
            auto const normals = bake.capture_linear(renderer::Output::Normals);
            ASSERT_GT(std::ranges::count(ids.pixels, plant.id), 0);
            atlas.append(1.F, depth / float(slice->indices.size() / 3), std::span(ids.pixels), plant.id, normals.pixels);
        }
        auto impostor = plant;
        atlas.apply(impostor.mesh, impostor.material);
        auto exact_world = test::world(), card_world = exact_world;
        for (unsigned i = 0; i < 117; ++i) {
            plant.id = impostor.id = 100U + i;
            test::set_translation(plant, {2.1F * (float(i % 13) - 6), 2.1F * (float(i / 13) - 4), 0});
            impostor.transform = plant.transform;
            impostor.bounds = test::bounds(impostor);
            exact_world.sections.push_back(plant);
            card_world.sections.push_back(impostor);
        }
        renderer::Renderer exact(device, test::shader_assets()), proxy(device, test::shader_assets());
        exact.resize(width, height);
        proxy.resize(width, height);
        test::publish(exact, exact_world, false);
        test::publish(proxy, card_world, false);
        struct Pose {
            float distance, yaw;
        };
        for (auto const pose : {Pose{5, 0}, Pose{24, 0}, Pose{24, .55F}}) {
            auto camera = exact_world.camera;
            camera.position = {-pose.distance * std::sin(pose.yaw), 0, -pose.distance * std::cos(pose.yaw)};
            camera.yaw = pose.yaw;
            std::array<Series, 2> timings{};
            constexpr unsigned    warmup = 5;
            for (unsigned pair = 0; pair < warmup + samples; ++pair) {
                for (unsigned order = 0; order < 2; ++order) {
                    auto const variant = (pair + order) % 2;
                    auto&      view = variant ? proxy : exact;
                    view.draw(camera, options);
                    auto frame = view.latest_completed_frame();
                    ASSERT_TRUE(frame && frame->frame_id == view.last_recorded_frame_id() && frame->scene_gpu_ms());
                    ASSERT_TRUE(frame->plan.effective.visibility_buffer());
                    if (pair >= warmup)
                        timings[variant][pair - warmup] = *frame->scene_gpu_ms();
                }
            }
            auto const reference = exact.capture_linear(), actual = proxy.capture_linear();
            auto const original = exact.capture_surface_ids(), replacement = proxy.capture_surface_ids();
            unsigned   mismatch = 0, covered = 0, proxy_covered = 0;
            double     energy = 0, error = 0;
            for (std::size_t i = 0; i < original.pixels.size(); ++i) {
                auto       plant_id = [](auto id) { return id >= 100 && id < 217; };
                bool const a = plant_id(original.pixels[i]), b = plant_id(replacement.pixels[i]);
                covered += a;
                proxy_covered += b;
                mismatch += a != b;
                if (!a && !b)
                    continue;
                for (unsigned channel = 0; channel < 3; ++channel) {
                    double const ref = reference.pixels[4 * i + channel], delta = actual.pixels[4 * i + channel] - ref;
                    energy += ref * ref;
                    error += delta * delta;
                }
            }
            ASSERT_GT(covered, 0U);
            ASSERT_GT(proxy_covered, 0U);
            ASSERT_GT(energy, 0.);
            ASSERT_TRUE(std::isfinite(error));
            if (!test::runtime_options().artifacts.empty()) {
                auto const label = std::format("distance-{}-yaw-{}", pose.distance, pose.yaw);
                if (layers == 1)
                    platform::write_png(evidence.path() / (label + "-exact.png"), width, height, exact.capture());
                platform::write_png(evidence.path() / (label + std::format("-layers-{}.png", layers)), width, height, proxy.capture());
            }
            for (auto& series : timings)
                std::ranges::sort(series);
            constexpr auto p95 = (samples - 1) * 95 / 100;
            std::cout << "Foliage layers=" << layers << " distance=" << pose.distance << " yaw=" << pose.yaw
                      << " exact_median_ms=" << median(timings[0]) << " card_median_ms=" << median(timings[1])
                      << " exact_p95_ms=" << timings[0][p95] << " card_p95_ms=" << timings[1][p95]
                      << " exact_worst_ms=" << timings[0].back() << " card_worst_ms=" << timings[1].back() << " covered_px=" << covered
                      << " card_px=" << proxy_covered << " coverage_xor_px=" << mismatch
                      << " relative_rgb_rmse=" << std::sqrt(error / energy) << '\n';
        }
    }
}
TEST(RendererGeometryComparisonGpu, ScalarAndWaveFrustumMasks) {
    graphics::Device device(test::validation());
    if (!device.capabilities().wave_operations || !device.timestamp_frequency() ||
        !graphics::graphics_diagnostics_options().gpu_timestamps) {
        GTEST_SKIP() << "Wave operations and direct queue timestamps are required.";
    }
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto const world = textured_grid();
    static_cast<void>(test::publish(viewer, world, false));
    renderer::FrameOptions options;
    options.technique = renderer::Technique::Off;
    options.ambient_occlusion = false;
    options.mesh_cluster_culling = true;
    options.gpu_frustum_culling = true;
    options.gpu_occlusion_culling = false;
    std::array<Series, 2> timings{};
    std::vector<unsigned> reference;
    platform::LinearImage image;
    constexpr unsigned    warmup = 5;
    // Alternate submission order and keep the same resident cluster stream.
    for (unsigned pair = 0; pair < warmup + samples; ++pair) {
        for (unsigned order = 0; order < 2; ++order) {
            unsigned const variant = (pair + order) % 2U;
            options.wave_culling = variant != 0;
            viewer.draw(world.camera, options);
            auto const frame = viewer.latest_completed_frame();
            ASSERT_TRUE(frame);
            ASSERT_EQ(frame->frame_id, viewer.last_recorded_frame_id());
            ASSERT_EQ(frame->status, diagnostics::Status::Valid);
            ASSERT_EQ(frame->gpu.status, diagnostics::Status::Valid);
            ASSERT_TRUE(frame->plan.effective.mesh_cluster_culling && frame->plan.effective.gpu_frustum_culling);
            ASSERT_EQ(frame->plan.effective.wave_culling, options.wave_culling);
            ASSERT_TRUE(frame->timings.measured(Stage::Culling));
            if (pair >= warmup) {
                timings[variant][pair - warmup] = frame->timings.stage(Stage::Culling);
            }
            if (pair != 0 && pair + 1U != warmup + samples)
                continue;
            auto const counts = viewer.capture_culling_counts();
            if (reference.empty()) {
                reference = counts;
                image = viewer.capture_linear();
                ASSERT_GT(std::ranges::count(reference, 1U), 0);
                ASSERT_GT(std::ranges::count(reference, 0U), 0);
            } else {
                ASSERT_EQ(counts, reference);
                EXPECT_EQ(relative_rgb_error(viewer.capture_linear(), image), 0.);
            }
        }
    }
    std::cout << std::format("Frustum masks {}/{} visible, {} measured pairs, scalar / wave median culling GPU ms {:.6f} / {:.6f}.\n",
                             std::ranges::count(reference, 1U), reference.size(), samples, median(timings[0]), median(timings[1]));
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, ClusteredVisibilityResolvesOriginalTriangles) {
    graphics::Device   device(test::validation());
    renderer::Renderer direct(device, test::shader_assets()), culled(device, test::shader_assets());
    direct.resize(width, height);
    culled.resize(width, height);
    auto world = textured_grid();
    auto right = world.sections.front();
    right.id = 19;
    test::set_scale(right, {-1.F, 1.F, 1.F});
    test::set_translation(right, {8, 0, 0});
    test::set_translation(world.sections.front(), {-8, 0, 0});
    world.sections.push_back(right);
    test::publish(direct, world, false);
    test::publish(culled, world, false);
    renderer::FrameOptions control;
    control.capture_guides = true;
    control.gpu_frustum_culling = control.gpu_shadow_culling = control.ambient_occlusion = false;
    control.technique = renderer::Technique::Off;
    auto options = control;
    options.gpu_frustum_culling = options.mesh_cluster_culling = true;
    options.capture_occlusion_counts = true;
    std::vector<unsigned> reference;
    for (unsigned frame = 0; frame < 4; ++frame) {
        SCOPED_TRACE(frame);
        options.wave_culling = (frame & 1U) != 0;
        options.gpu_occlusion_culling = frame >= 2U;
        world.camera.position.x = frame < 2U ? 0.F : 0.125F * float(frame);
        direct.draw(world.camera, control);
        culled.draw(world.camera, options);
        auto const& plan = culled.frame_plan();
        ASSERT_TRUE(plan.effective.visibility_buffer() && plan.effective.mesh_cluster_culling);
        ASSERT_TRUE(plan.executes(Stage::Culling) && plan.executes(Stage::DepthPrepass));
        ASSERT_EQ(plan.executes(Stage::OcclusionCulling), options.gpu_occlusion_culling);
        auto const ids = direct.capture_surface_ids().pixels;
        ASSERT_GT(std::ranges::count(ids, 12U), width * height / 3U);
        ASSERT_GT(std::ranges::count(ids, 19U), width * height / 3U);
        EXPECT_EQ(culled.capture_surface_ids().pixels, ids);
        // Durable IDs alone would miss a draw-relative primitive indexing
        // another triangle of the same mesh. Check UVs, facing and history.
        EXPECT_EQ(relative_rgb_error(culled.capture_linear(), direct.capture_linear()), 0.);
        for (auto output : {renderer::Output::Normals, renderer::Output::MotionVectors}) {
            auto const expected = direct.capture_linear(output);
            auto const actual = culled.capture_linear(output);
            EXPECT_EQ(actual.pixels, expected.pixels);
        }
        auto const counts = culled.capture_culling_counts();
        EXPECT_GT(counts.size(), 64U);
        EXPECT_GT(std::ranges::count(counts, 0U), 0);
        EXPECT_GT(std::ranges::count_if(counts, [](unsigned n) { return n != 0U; }), 0);
        if (!frame)
            reference = counts;
        if (frame == 1)
            EXPECT_EQ(counts, reference);
    }
    device.wait_idle();
}

// The cluster stream can reorder primitives. Compare the original triangle,
// entity and facing at each pixel rather than draw-local visibility words.
struct GeometryTruth {
    std::vector<std::uint8_t>                  depth;
    std::vector<renderer::Renderer::SourceHit> hits;
};

GeometryTruth capture_geometry_truth(renderer::Renderer& view, scene::Camera const& camera, renderer::FrameOptions const& options) {
    view.draw(camera, options);
    auto const& plan = view.frame_plan();
    EXPECT_TRUE(plan.available() && plan.effective.visibility_buffer());
    EXPECT_EQ(plan.effective.gpu_frustum_culling, options.gpu_frustum_culling);
    EXPECT_EQ(plan.effective.mesh_cluster_culling, options.mesh_cluster_culling);
    EXPECT_EQ(plan.effective.gpu_occlusion_culling, options.gpu_occlusion_culling);
    EXPECT_EQ(plan.effective.static_mesh_lod_error_pixels, options.static_mesh_lod_error_pixels);
    EXPECT_EQ(plan.effective.mesh_page_budget_kib, options.mesh_page_budget_kib);
    EXPECT_FALSE(plan.effective.gpu_geometry || plan.integrates_paths());
    EXPECT_TRUE(plan.executes(Stage::DepthPrepass));
    for (unsigned i = 0; i < renderer::stages.size(); ++i) {
        auto const stage = static_cast<Stage>(i);
        bool const expected = stage == Stage::DepthPrepass || stage == Stage::Preview ||
                              (stage == Stage::Culling && options.gpu_frustum_culling) ||
                              ((stage == Stage::DepthPyramid || stage == Stage::OcclusionCulling) && options.gpu_occlusion_culling);
        EXPECT_EQ(plan.executes(stage), expected) << renderer::stages[i].key;
    }
    GeometryTruth result{view.capture_visibility().depth, view.capture_source_hits()};
    EXPECT_EQ(result.hits.size(), width * height);
    EXPECT_EQ(result.depth.size(), 4U * width * height);
    EXPECT_TRUE(std::ranges::any_of(result.hits, [](auto const& hit) { return hit.entity != 0; }));
    if (!options.static_mesh_lod_error_pixels)
        EXPECT_FALSE(std::ranges::any_of(result.hits, [](auto const& hit) { return hit.entity && hit.triangle == ~0U; }));
    return result;
}

void check_geometry_truth(GeometryTruth const& truth, GeometryTruth const& actual) {
    EXPECT_EQ(truth.depth, actual.depth);
    auto const [expected, found] = std::ranges::mismatch(truth.hits, actual.hits);
    EXPECT_TRUE(expected == truth.hits.end() && found == actual.hits.end())
        << "First different source hit at pixel " << (expected - truth.hits.begin());
}

TEST(RendererGeometryComparisonGpu, FullDetailFrustumIsolation) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         direct(device, test::shader_assets()), culled(device, test::shader_assets());
    direct.resize(width, height);
    culled.resize(width, height);
    auto world = scene::geometry_fixture("geo-grid", 4096);
    auto baseline = geometry_fixture_options(Output::VisibilityRow);
    baseline.gpu_frustum_culling = false;
    auto frustum = baseline;
    frustum.gpu_frustum_culling = true;
    direct.set_capture_world(world, {&baseline, 1});
    culled.set_capture_world(world, {&frustum, 1});
    for (float x : {1.25F, -1.25F, 1.25F}) {
        SCOPED_TRACE(x);
        world.camera.position.x = x;
        auto const truth = capture_geometry_truth(direct, world.camera, baseline);
        check_geometry_truth(truth, capture_geometry_truth(culled, world.camera, frustum));
        auto const counts = culled.capture_culling_decisions().counts();
        ASSERT_EQ(counts.candidates, world.sections.size());
        EXPECT_GT(counts.final_visible, 0U);
        EXPECT_LT(counts.final_visible, counts.candidates);
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, FullDetailClusterIsolation) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         source(device, test::shader_assets()), clustered(device, test::shader_assets());
    source.resize(width, height);
    clustered.resize(width, height);
    auto world = scene::geometry_fixture("geo-relief");
    auto frustum = geometry_fixture_options(Output::VisibilityRow);
    auto direct = frustum;
    direct.gpu_frustum_culling = false;
    auto clusters = frustum;
    clusters.mesh_cluster_culling = true;
    source.set_capture_world(world, {&frustum, 1});
    clustered.set_capture_world(world, {&clusters, 1});
    for (float x : {0.F, 7.5F, -7.5F}) {
        SCOPED_TRACE(x);
        world.camera.position.x = x;
        auto const truth = capture_geometry_truth(source, world.camera, direct);
        check_geometry_truth(truth, capture_geometry_truth(source, world.camera, frustum));
        check_geometry_truth(truth, capture_geometry_truth(clustered, world.camera, clusters));
        auto const decisions = clustered.capture_culling_decisions();
        auto const counts = decisions.counts();
        EXPECT_GT(counts.candidates, world.sections.size());
        EXPECT_GT(counts.final_visible, 0U);
        EXPECT_LT(counts.final_visible, counts.candidates);
        auto const indices = std::accumulate(decisions.rows.begin(), decisions.rows.end(), 0U,
                                             [](unsigned total, auto const& row) { return total + row.index_count; });
        EXPECT_EQ(indices, world.sections.front().mesh->indices.size());
    }
    // Leave a hole in a whole-mesh instance run immediately after the
    // clustered relief. This emits two indexed records in one block. A
    // stale primitive base or the wider cluster stride loses a visible face.
    world.camera.position.x = 0;
    auto box = test::section(2);
    test::set_scale(box, {.25F, .25F, .25F});
    for (float x : {-.42F, 30.F, .42F}) {
        test::set_translation(box, {x, 0, -.6F});
        box.bounds = test::bounds(box);
        world.sections.push_back(box);
        ++box.id;
    }
    world.bounds.min.z = -1;
    world.bounds.max.x = 31;
    source.set_capture_world(world, {&direct, 1});
    clustered.set_capture_world(world, {&clusters, 1});
    auto const truth = capture_geometry_truth(source, world.camera, direct);
    for (unsigned id : {1U, 2U, 4U}) {
        ASSERT_GT(std::ranges::count(truth.hits, id, &Renderer::SourceHit::entity), 100);
    }
    ASSERT_EQ(std::ranges::count(truth.hits, 3U, &Renderer::SourceHit::entity), 0);
    for (bool wave : {false, true}) {
        if (wave && !device.capabilities().wave_operations) {
            continue;
        }
        clusters.wave_culling = wave;
        check_geometry_truth(truth, capture_geometry_truth(clustered, world.camera, clusters));
        auto const completed = clustered.latest_completed_frame();
        ASSERT_TRUE(completed);
        ASSERT_EQ(completed->plan.effective.wave_culling, wave);
        auto const& draws = completed->workload.submissions[static_cast<unsigned>(Stage::DepthPrepass)];
        EXPECT_GT(draws.primitive_base_calls, 0U);
        EXPECT_EQ(draws.indirect - draws.primitive_base_calls, 1U);
        auto const counts = clustered.capture_culling_counts();
        ASSERT_FALSE(counts.empty());
        EXPECT_EQ(counts.back(), 2U);
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, FullDetailHiZIsolation) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         source(device, test::shader_assets()), occlusion(device, test::shader_assets());
    source.resize(width, height);
    occlusion.resize(width, height);
    auto world = scene::geometry_fixture("geo-partial", 129);
    auto frustum = geometry_fixture_options(Output::VisibilityRow);
    auto direct = frustum;
    direct.gpu_frustum_culling = false;
    auto hiz = frustum;
    hiz.gpu_occlusion_culling = true;
    hiz.depth_prediction = DepthPrediction::Enabled;
    source.set_capture_world(world, {&frustum, 1});
    occlusion.set_capture_world(world, {&hiz, 1});
    // The left stack (rows 1..64) starts entirely behind the wall. A small
    // orthographic turn moves its distant layers past the wall's right edge.
    for (auto mode : {DepthPrediction::Enabled, DepthPrediction::Measure}) {
        SCOPED_TRACE(static_cast<unsigned>(mode));
        hiz.depth_prediction = mode;
        occlusion.reset_surface_history();
        constexpr std::array yaw{0.F, 0.F, -.0125F, 0.F};
        for (unsigned i = 0; i < yaw.size(); ++i) {
            SCOPED_TRACE(i);
            world.camera.yaw = yaw[i];
            if (i && yaw[i] != yaw[i - 1])
                occlusion.camera_moved();
            auto const truth = capture_geometry_truth(source, world.camera, direct);
            check_geometry_truth(truth, capture_geometry_truth(source, world.camera, frustum));
            auto const reference = source.capture_culling_decisions().counts();
            check_geometry_truth(truth, capture_geometry_truth(occlusion, world.camera, hiz));
            EXPECT_EQ(occlusion.frame_plan().effective.depth_prediction, i ? mode : DepthPrediction::Off);
            auto const decisions = occlusion.capture_culling_decisions();
            auto const counts = decisions.counts();
            ASSERT_EQ(counts.candidates, world.sections.size());
            EXPECT_EQ(decisions.prediction_measured, i && mode == DepthPrediction::Measure);
            if (i == 1) {
                ASSERT_EQ(reference.final_visible, world.sections.size());
                EXPECT_LT(counts.final_visible, reference.final_visible);
            }
            auto const open = std::ranges::any_of(truth.hits, [](auto const& hit) { return hit.entity >= 2 && hit.entity <= 65; });
            EXPECT_EQ(open, i == 2);
            if (i == 2 && mode == DepthPrediction::Measure)
                EXPECT_GT(counts.recovered, 0U);
        }
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, WholeMeshLodThenPagingIsolation) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(width, height);
    auto  world = scene::geometry_fixture("geo-relief");
    auto& camera = world.camera;
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 24.F;
    camera.orthographic_height_m = 16.F;
    camera.near_distance_m = .1F;
    camera.far_distance_m = 4.F;
    // At 16 pixels per metre the authored 16 x 8 m sheet has an exact
    // 256 x 128 footprint. No screen sample lies on the outer border.
    constexpr unsigned covered = 256U * 128U;
    auto const         triangles = world.sections.front().mesh->indices.size() / 3;
    auto               source = geometry_fixture_options(Output::VisibilityRow);
    source.gpu_frustum_culling = false;
    view.set_capture_world(world, {&source, 1});
    auto const truth = capture_geometry_truth(view, camera, source);
    ASSERT_EQ(truth.hits.size(), width * height);
    ASSERT_EQ(truth.depth.size(), sizeof(float) * width * height);
    auto const depth = [](GeometryTruth const& capture, std::size_t pixel) {
        float z;
        std::memcpy(&z, capture.depth.data() + pixel * sizeof(float), sizeof(float));
        return z;
    };
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            unsigned const i = y * width + x;
            bool const     sheet = x >= 64 && x < 320 && y >= 64 && y < 192;
            ASSERT_EQ(truth.hits[i].entity, sheet ? 1U : 0U) << x << "," << y;
            if (sheet) {
                ASSERT_LT(truth.hits[i].triangle, triangles);
                auto const distance = camera.near_distance_m + depth(truth, i) * (camera.far_distance_m - camera.near_distance_m);
                ASSERT_NEAR(distance, 2.F, .08001F);
            } else
                ASSERT_EQ(depth(truth, i), 1.F);
        }
    }

    // Keep the entire scene and publication alive. Every step changes one
    // setting so failures can be attributed to simplification or admission.
    auto compare = [&](GeometryTruth const& candidate) {
        ASSERT_EQ(candidate.hits.size(), truth.hits.size());
        ASSERT_EQ(candidate.depth.size(), truth.depth.size());
        std::size_t changed = 0, simplified = 0;
        double      squared = 0, maximum = 0;
        for (std::size_t i = 0; i < truth.hits.size(); ++i) {
            auto const& hit = candidate.hits[i];
            auto const& expected = truth.hits[i];
            ASSERT_EQ(hit.entity, expected.entity) << i;
            ASSERT_EQ(hit.primitive, expected.primitive) << i;
            ASSERT_EQ(hit.front_face, expected.front_face) << i;
            if (!hit.entity) {
                ASSERT_EQ(depth(candidate, i), 1.F);
                continue;
            }
            if (hit.triangle == ~0U)
                ++simplified;
            else
                ASSERT_EQ(hit.triangle, expected.triangle) << i;
            double const delta = std::abs(double(depth(candidate, i)) - depth(truth, i)) * (camera.far_distance_m - camera.near_distance_m);
            ASSERT_TRUE(std::isfinite(delta));
            changed += delta > 1.e-5;
            maximum = std::max(maximum, delta);
            squared += delta * delta;
        }
        auto const& status = view.mesh_lods();
        auto const& pages = status.paging;
        EXPECT_EQ(status.source_triangles, triangles);
        EXPECT_LT(status.rendered_triangles, triangles);
        EXPECT_EQ(status.coarsened_sections, 1U);
        EXPECT_GT(simplified, 0U);
        EXPECT_GT(changed, 0U);
        // Fixture-specific depth guardrails, separate from the projected
        // simplifier error used to select each level.
        auto const rms = std::sqrt(squared / covered);
        EXPECT_LT(rms, .006);
        EXPECT_LT(maximum, .025);
        std::cout << std::format("relief triangles={} pages={}/{} changed_depth_pixels={} simplified_pixels={} rms_m={} max_m={}\n",
                                 status.rendered_triangles, pages.resident, pages.pages, changed, simplified, rms, maximum);
    };
    auto lod = source;
    lod.static_mesh_lod_error_pixels = 4.F;
    auto const reduced = capture_geometry_truth(view, camera, lod);
    ASSERT_NO_FATAL_FAILURE(compare(reduced));
    EXPECT_EQ(view.mesh_lods().paging.pages, 0U);
    EXPECT_LE(view.mesh_lods().maximum_error_pixels, lod.static_mesh_lod_error_pixels);
    auto paged = lod;
    paged.mesh_page_budget_kib = 32768;
    auto const partitioned = capture_geometry_truth(view, camera, paged);
    ASSERT_NO_FATAL_FAILURE(compare(partitioned));
    EXPECT_NE(partitioned.depth, reduced.depth);
    EXPECT_GT(view.mesh_lods().paging.page_rows, 1U);
    EXPECT_GT(view.mesh_lods().paging.committed_bytes, 0U);
    EXPECT_EQ(view.mesh_lods().paging.over_budget, 0U);
    EXPECT_LE(view.mesh_lods().maximum_error_pixels, lod.static_mesh_lod_error_pixels);

    // Demand original triangles, remove almost all detail capacity, then
    // restore it without changing projected error or touching the camera.
    paged.static_mesh_lod_error_pixels = .00001F;
    auto funded = [&] {
        check_geometry_truth(truth, capture_geometry_truth(view, camera, paged));
        auto const& pages = view.mesh_lods().paging;
        EXPECT_GT(pages.requested, 1U);
        EXPECT_EQ(pages.requested, pages.resident);
        EXPECT_EQ(pages.over_budget, 0U);
        EXPECT_GT(pages.resident_bytes, 0U);
        EXPECT_LE(pages.resident_bytes, paged.mesh_page_budget_kib * 1024U);
        EXPECT_EQ(view.mesh_lods().rendered_triangles, triangles);
    };
    funded();
    paged.mesh_page_budget_kib = 1;
    ASSERT_NO_FATAL_FAILURE(compare(capture_geometry_truth(view, camera, paged)));
    auto const& limited = view.mesh_lods().paging;
    EXPECT_GT(limited.over_budget, 0U);
    EXPECT_EQ(limited.requested, limited.resident + limited.over_budget);
    EXPECT_LE(limited.resident_bytes, 1024U);
    EXPECT_GT(view.mesh_lods().maximum_error_pixels, paged.static_mesh_lod_error_pixels);
    paged.mesh_page_budget_kib = 32768;
    funded();
    paged.mesh_page_budget_kib = 0;
    check_geometry_truth(truth, capture_geometry_truth(view, camera, paged));
    EXPECT_EQ(view.mesh_lods().paging.pages, 0U);
    check_geometry_truth(truth, capture_geometry_truth(view, camera, source));
    device.wait_idle();
}

TEST(RendererGeometryComparisonCpu, ProducerQueries) {
    using renderer::geometry_contract;
    auto       row = textured_grid().sections.front();
    auto const source = geometry_contract(row);
    EXPECT_EQ(source.producer, "rigid");
    EXPECT_TRUE(source.camera_detail);
    EXPECT_TRUE(source.raster);
    EXPECT_TRUE(source.exact_rays);
    row.foliage_owner = 33;
    EXPECT_EQ(geometry_contract(row).producer, "foliage");
    EXPECT_TRUE(geometry_contract(row).camera_detail);
    row.material.alpha_cutoff = .5F;
    EXPECT_FALSE(geometry_contract(row).camera_detail);
    EXPECT_TRUE(geometry_contract(row).exact_rays);
    row.material.alpha_cutoff = 0;
    row.foliage_owner = 0;
    auto terrain = std::make_shared<assets::TerrainChunkGeometry>();
    terrain->levels.push_back({row.mesh});
    row.terrain_lods = terrain;
    EXPECT_EQ(geometry_contract(row).producer, "terrain_chunk");
    EXPECT_FALSE(geometry_contract(row).camera_detail);
    EXPECT_TRUE(geometry_contract(row).exact_rays);
    row.mesh = scene::geometry_fixture("geo-plane").sections.front().mesh;
    terrain->levels.push_back({row.mesh});
    EXPECT_EQ(geometry_contract(row).ray_query, "proxy");
    EXPECT_FALSE(geometry_contract(row).exact_rays);
    row.terrain_lods.reset();
    row.static_mesh_lod = 1;
    EXPECT_EQ(geometry_contract(row).ray_query, "proxy");
    row.static_mesh_lod = 0;
    row.readers.rays = false;
    EXPECT_EQ(geometry_contract(row).ray_query, "unsupported");
    row.readers.rays = true;
    auto mesh = std::make_shared<assets::MeshAsset>();
    row.mesh = mesh;
    for (auto topology : {assets::MeshTopology::Lines, assets::MeshTopology::Points}) {
        mesh->topology = topology;
        auto const contract = geometry_contract(row);
        EXPECT_EQ(contract.topology, topology == assets::MeshTopology::Lines ? "lines" : "points");
        EXPECT_TRUE(contract.raster);
        EXPECT_FALSE(contract.camera_detail);
        EXPECT_FALSE(contract.exact_rays);
        EXPECT_EQ(contract.ray_query, "unsupported");
        EXPECT_FALSE(contract.limitation.empty());
    }
    row.mesh.reset();
    EXPECT_FALSE(geometry_contract(row).raster);
    EXPECT_FALSE(geometry_contract(row).exact_rays);
}

TEST(RendererGeometryComparisonCpu, GeneratedGeometryContracts) {
    auto const cloth = renderer::geometry_contract(scene::cloth_section({}));
    EXPECT_EQ(cloth.producer, "cloth");
    EXPECT_EQ(cloth.lifetime, "simulation_step");
    EXPECT_EQ(cloth.bounds, "posed_mesh");
    EXPECT_TRUE(cloth.exact_rays);
    auto world = scene::RenderWorldSnapshot{};
    auto batch =
        std::make_shared<scene::ParticleBatch>(scene::particle_batch(17, {}, DirectX::XMMatrixIdentity(), std::chrono::seconds(1)));
    ASSERT_GT(batch->count, 0U);
    world.particle_batch = batch;
    renderer::GeometryInventory compact(world);
    ASSERT_EQ(compact.sources.size(), 1U);
    EXPECT_EQ(compact.sources.front().count, batch->count);
    EXPECT_EQ(compact.sources.front().contract.ray_query, "materialize");
    EXPECT_FALSE(compact.sources.front().contract.exact_rays);
    scene::materialize_particles(world);
    renderer::GeometryInventory expanded(world);
    ASSERT_EQ(expanded.sources.size(), 1U);
    EXPECT_EQ(expanded.sources.front().count, batch->count);
    auto const& contract = expanded.sources.front().contract;
    EXPECT_EQ(contract.producer, "particles");
    EXPECT_EQ(contract.lifetime, "simulation_step");
    EXPECT_EQ(contract.ray_query, "exact");
    EXPECT_TRUE(contract.exact_rays);

    auto points = std::make_shared<assets::MeshAsset>();
    points->topology = assets::MeshTopology::Points;
    batch->prototype.mesh = points;
    batch->prototype.material.alpha_blend = true;
    world.sections.clear();
    world.particle_batch = batch;
    renderer::GeometryInventory custom(world);
    ASSERT_EQ(custom.sources.size(), 1U);
    EXPECT_EQ(custom.sources.front().contract.topology, "points");
    EXPECT_EQ(custom.sources.front().contract.surface, "ordered");
    EXPECT_EQ(custom.sources.front().contract.ray_query, "unsupported");
}

TEST(RendererGeometryComparisonCpu, RebuildsUndersizedCachedLeaf) {
    test::TestDirectory              dir;
    assets::DerivedDataOptions const cache{.directory = dir.path() / "products"};
    auto                             source = textured_grid().sections.front().mesh;
    auto const                       original = assets::virtual_geometry_product(source, cache);
    auto                             bytes = [](auto const& values) {
        return std::span(reinterpret_cast<std::uint8_t const*>(values.data()), values.size() * sizeof(values.front()));
    };
    constexpr std::array<std::string_view, 1> layout{"MeshVertex72/GeometryGroup40/64v124t/fanout4/folded2/border1"};
    assets::DerivedDataKey                    key{.product = "TajsGeometry",
                                                  .product_version = 1,
                                                  .builder_version = MESHOPTIMIZER_VERSION,
                                                  .input = bytes(source->vertices),
                                                  .settings = bytes(source->indices),
                                                  .dependency_versions = layout};
    auto                                      data = assets::derived_bytes(key, cache, [] { return std::vector<std::uint8_t>{}; });
    constexpr auto                            header = 2 * sizeof(unsigned);
    ASSERT_GT(data.size(), header + sizeof(assets::GeometryGroup));
    auto leaf = original.groups.front();
    ASSERT_GT(leaf.max.x, leaf.min.x);
    leaf.max.x = leaf.min.x;
    std::memcpy(data.data() + header, &leaf, sizeof(leaf));
    // Write through the DDC so the damaged bounds carry a valid checksum.
    static_cast<void>(assets::derived_bytes(key, cache, [&] { return data; }, true));
    auto const rebuilt = assets::virtual_geometry_product(source, cache);
    EXPECT_EQ(rebuilt.groups.at(0).max.x, original.groups.front().max.x);
    EXPECT_NE(assets::derived_bytes(key, cache, [] { return std::vector<std::uint8_t>{}; }), data);
}

TEST(RendererGeometryComparisonCpu, RejectsNonConservativeHierarchy) {
    auto const source = textured_grid().sections.front().mesh;
    auto       geometry = assets::cook_virtual_geometry(source);
    ASSERT_TRUE(assets::conservative_geometry_groups(geometry.groups));
    auto const parent = geometry.groups.front().parent;
    ASSERT_LT(parent, geometry.groups.size());
    auto const original = geometry.groups[parent];
    auto       check = [&] {
        EXPECT_FALSE(assets::conservative_geometry_groups(geometry.groups));
        EXPECT_THROW((void)renderer::resident_geometry(geometry, 1, 1), std::invalid_argument);
        EXPECT_THROW((void)assets::select_geometry_cut(geometry, {0, 0, 0, 1}, 1, 1), std::invalid_argument);
        EXPECT_THROW((void)assets::partition_virtual_geometry(source, geometry, 32), std::invalid_argument);
    };
    geometry.groups[parent].max.x = geometry.groups.front().max.x - .01F;
    check();
    geometry.groups[parent] = original;
    geometry.groups.front().error_m = original.error_m + 1;
    check();
    geometry.groups.front().error_m = 0;
    geometry.groups[parent].min.z = std::numeric_limits<float>::quiet_NaN();
    check();
}

TEST(RendererGeometryComparisonGpu, ObliqueNearPlaneCut) {
    using namespace DirectX;
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         gpu(device, test::shader_assets()), reference(device, test::shader_assets());
    gpu.resize(width, height);
    reference.resize(width, height);
    auto  world = textured_grid();
    auto& camera = world.camera;
    camera.position = {0, 0, -24};
    camera.yaw = .12F;
    camera.orthographic_width_m = 28;
    camera.orthographic_height_m = 20;
    auto const      geometry = assets::cook_virtual_geometry(world.sections.front().mesh);
    constexpr float tolerance = 1e5F;
    auto const      control = geometry_fixture_options(Output::VisibilityRow);
    auto            options = control;
    options.gpu_frustum_culling = true;
    for (auto projection : {scene::CameraProjection::Perspective, scene::CameraProjection::Orthographic}) {
        camera.projection_kind = projection;
        float const focal = geometry_focal_pixels(camera, width, height);
        auto        publication = resident_geometry(geometry, focal, tolerance);
        auto        published = world;
        published.sections.front().mesh_clusters = std::make_shared<assets::ClusteredMesh>(std::move(publication.draws));
        published.sections.front().mesh = published.sections.front().mesh_clusters->mesh;
        test::publish(gpu, published, false);
        for (float near_m : {20.F, 24.F, 20.F}) {
            SCOPED_TRACE(near_m);
            camera.near_distance_m = near_m;
            auto const transposed = XMMatrixTranspose(camera.view() * camera.projection(float(width) / height));
            XMFLOAT4   w{}, z{};
            XMStoreFloat4(&w, transposed.r[3]);
            XMStoreFloat4(&z, transposed.r[2]);
            auto const roots = assets::select_geometry_cut(geometry, w, focal, tolerance);
            auto const cut = assets::select_geometry_cut(geometry, w, focal, tolerance, {}, z);
            if (near_m == 24.F) {
                ASSERT_GT(cut.size(), roots.size());
                ASSERT_TRUE(std::ranges::any_of(cut, [&](auto i) { return geometry.groups[i].error_m == 0; }));
                ASSERT_TRUE(std::ranges::any_of(cut, [&](auto i) { return geometry.groups[i].error_m > 0; }));
            } else
                EXPECT_EQ(cut, roots);
            auto mesh = std::make_shared<assets::MeshAsset>(*geometry.mesh);
            mesh->indices.clear();
            std::vector<bool> selected(geometry.groups.size());
            for (auto i : cut) {
                selected[i] = true;
                auto const& group = geometry.groups[i];
                auto        indices = std::span(geometry.mesh->indices).subspan(group.first_index, group.index_count);
                mesh->indices.insert(mesh->indices.end(), indices.begin(), indices.end());
            }
            auto cpu = world;
            cpu.sections.front().mesh = mesh;
            reference.set_capture_world(cpu, {&control, 1});
            reference.draw(camera, control);
            auto const expected = reference.capture_linear(Output::Depth);
            for (bool wave : {false, true}) {
                if (wave && !device.capabilities().wave_operations)
                    continue;
                options.wave_culling = wave;
                gpu.camera_moved();
                gpu.draw(camera, options);
                auto const counts = gpu.capture_culling_counts();
                ASSERT_EQ(counts.size(), publication.cooked_groups.size());
                unsigned submitted = 0;
                for (unsigned j = 0; j < counts.size(); ++j) {
                    if (!counts[j])
                        continue;
                    ASSERT_TRUE(selected[publication.cooked_groups[j]]);
                    ++submitted;
                }
                ASSERT_GT(submitted, 0U);
                EXPECT_EQ(gpu.capture_linear(Output::Depth).pixels, expected.pixels);
            }
        }
    }
}

void run_resident_hierarchy_cuts(bool measure_timing) {
    using namespace DirectX;
    graphics::Device device(test::validation());
    if (measure_timing && (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps))
        GTEST_SKIP() << "Direct queue timestamps are required.";
    renderer::Renderer gpu(device, test::shader_assets()), reference(device, test::shader_assets());
    gpu.resize(width, height);
    reference.resize(width, height);
    auto       world = textured_grid();
    auto&      row = world.sections.front();
    auto const geometry = assets::cook_virtual_geometry(row.mesh);
    ASSERT_GT(geometry.groups.back().error_m, 0.F);
    auto const             projection = world.camera.projection(float(width) / height);
    auto const             focal = renderer::geometry_focal_pixels(world.camera, width, height);
    renderer::FrameOptions options;
    options.capture_guides = true;
    options.gpu_frustum_culling = options.capture_occlusion_counts = true;
    options.mesh_cluster_culling = options.gpu_occlusion_culling = options.gpu_shadow_culling = options.ambient_occlusion = false;
    options.technique = renderer::Technique::Off;
    std::vector<unsigned char> resident(geometry.groups.size(), 1);
    unsigned const             trial_limit = measure_timing ? 2U : 4U;
    for (unsigned trial = 0; trial < trial_limit; ++trial) {
        auto const tolerance = trial == 1 ? 1.F : 0.F;
        resident.front() = trial == 2 ? 0 : 1;
        auto publication = renderer::resident_geometry(geometry, focal, tolerance, resident);
        row.mesh_clusters = std::make_shared<assets::ClusteredMesh>(std::move(publication.draws));
        row.mesh = row.mesh_clusters->mesh;
        if (trial == 2) {
            ASSERT_LT(row.mesh->indices.size(), geometry.mesh->indices.size());
            ASSERT_LT(row.mesh->vertices.size(), geometry.mesh->vertices.size());
        }
        test::publish(gpu, world, false);
        for (float distance : {24.F, 80.F, 200.F}) {
            world.camera.position.z = -distance;
            auto const vp = world.camera.view() * projection;
            XMFLOAT4   w{};
            XMStoreFloat4(&w, XMMatrixTranspose(vp).r[3]);
            auto const cut = assets::select_geometry_cut(geometry, w, focal, tolerance, resident);
            if (trial == 2) {
                ASSERT_EQ(std::ranges::count(cut, geometry.groups.front().parent), 1);
                ASSERT_EQ(std::ranges::count(cut, 0U), 0);
            }
            std::vector<unsigned> expected(geometry.groups.size());
            auto                  mesh = std::make_shared<assets::MeshAsset>();
            mesh->vertices = geometry.mesh->vertices;
            mesh->min = row.mesh->min;
            mesh->max = row.mesh->max;
            mesh->texcoord_mask = 1;
            for (auto i : cut) {
                expected[i] = 1;
                auto const& group = geometry.groups[i];
                auto        indices = std::span(geometry.mesh->indices).subspan(group.first_index, group.index_count);
                mesh->indices.insert(mesh->indices.end(), indices.begin(), indices.end());
            }
            auto control = world;
            control.sections.front().mesh_clusters.reset();
            control.sections.front().mesh = mesh;
            test::publish(reference, control, false);
            reference.draw(world.camera, options);
            for (bool wave : {false, true}) {
                options.wave_culling = wave;
                gpu.draw(world.camera, options);
                ASSERT_TRUE(gpu.frame_plan().effective.visibility_buffer());
                std::vector<unsigned> mapped;
                for (auto id : publication.cooked_groups)
                    mapped.push_back(expected[id]);
                ASSERT_EQ(gpu.capture_culling_counts(), mapped);
                EXPECT_EQ(gpu.capture_surface_ids().pixels, reference.capture_surface_ids().pixels);
                EXPECT_EQ(gpu.capture_linear().pixels, reference.capture_linear().pixels);
            }
            if (measure_timing) {
                // Compare against a preselected static cut. This isolates the GPU
                // cost of selection and compaction, excluding CPU rebuilds and I/O.
                options.capture_occlusion_counts = false;
                Series selected{}, baked{};
                for (unsigned n = 0; n < samples + 5; ++n) {
                    for (unsigned j = 0; j < 2; ++j) {
                        bool const candidate = (n + j) % 2 == 0;
                        auto&      viewer = candidate ? gpu : reference;
                        viewer.draw(world.camera, options);
                        auto const frame = viewer.latest_completed_frame();
                        ASSERT_TRUE(frame);
                        ASSERT_EQ(frame->frame_id, viewer.last_recorded_frame_id());
                        ASSERT_TRUE(frame->scene_gpu_ms());
                        if (n >= 5)
                            (candidate ? selected : baked)[n - 5] = *frame->scene_gpu_ms();
                    }
                }
                std::cout << "resident GPU ms=" << median(selected) << " baked GPU ms=" << median(baked)
                          << " group cut distance=" << distance << " trial=" << trial << " groups=" << cut.size()
                          << " triangles=" << mesh->indices.size() / 3 << '\n';
                options.capture_occlusion_counts = true;
            }
        }
    }
    if (!measure_timing) {
        // Exhaust the indirect row budget with instances outside the frustum.
        // The remaining visible instance must render the leaf prefix exactly once.
        auto const original = world.sections.front();
        for (unsigned i = 0; i < 320; ++i) {
            auto& copy = world.sections.emplace_back(original);
            copy.id = 1000 + i;
            test::set_translation(copy, {1000.F + float(i), 0, 0});
        }
        test::publish(gpu, world, false);
        gpu.draw(world.camera, options);
        ASSERT_EQ(gpu.capture_culling_counts(), std::vector<unsigned>{1U});
        EXPECT_EQ(gpu.capture_surface_ids().pixels, reference.capture_surface_ids().pixels);
        EXPECT_EQ(gpu.capture_linear().pixels, reference.capture_linear().pixels);
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, ResidentHierarchyMatchesCpuCuts) { run_resident_hierarchy_cuts(false); }

TEST(RendererGeometryComparisonGpu, ResidentHierarchyCutTiming) { run_resident_hierarchy_cuts(true); }

static void settle_pages(renderer::Renderer&, scene::Camera const&, renderer::FrameOptions const&);

// Fixed 60 Hz pose increments, independent of benchmark throughput.
void advance(scene::Camera& camera, float yaw_step) {
    camera.position.x += 2.F / 60;
    camera.yaw += yaw_step;
}

// Sample completed queue intervals and per-view decisions. Capture/readback,
// initialization, and the drain after the last submission are outside CPU draw time.
void demand_route(renderer::Renderer& view, graphics::Device& device, scene::Camera camera, renderer::FrameOptions frame, unsigned steps,
                  std::function<void()> const& draw_other = {}, float yaw_step = -.01F) {
    using namespace renderer;
    auto const          start = view.page_demand();
    auto const          first = view.last_recorded_frame_id();
    double              elapsed = 0;
    std::vector<double> draws, intervals;
    draws.reserve(steps);
    intervals.reserve(steps);
    for (unsigned i = 1; i <= steps; ++i) {
        if (draw_other) {
            draw_other();
        }
        auto const begin = std::chrono::steady_clock::now();
        advance(camera, yaw_step);
        view.draw(camera, frame, FrameExecution::Queued);
        draws.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
        elapsed += draws.back();
    }
    device.wait_idle();
    view.collect_diagnostics();
    auto const frames = view.diagnostics_history(first);
    ASSERT_EQ(frames.size(), steps);
    auto const end = view.page_demand();
    auto const accepted = end.accepted - start.accepted;
    EXPECT_GT(accepted, 0U);
    EXPECT_LE(end.maximum_age_frames, 4U);
    EXPECT_GT(end.gpu_requests, start.gpu_requests);
    EXPECT_EQ(end.invalid, start.invalid);
    EXPECT_EQ(end.cpu_requests, start.cpu_requests);
    auto const outstanding = [](PageDemandStats const& stats) {
        return stats.issued - stats.accepted - stats.expired - stats.superseded - stats.invalid;
    };
    EXPECT_LE(outstanding(end), 1U);
    std::size_t uploads = 0, bytes = 0;
    unsigned    pinned = 0, refreshes = 0, unmet = 0;
    double      unmet_ms = 0;
    double      pinned_ms = 0, cull = 0, cpu = 0, gpu = 0, selection = 0;
    for (auto const& f : frames) {
        ASSERT_TRUE(f->plan.effective.gpu_geometry);
        ASSERT_TRUE(f->timings.measured(Stage::Culling));
        ASSERT_EQ(f->gpu.status, diagnostics::Status::Valid);
        ASSERT_GT(f->gpu.frequency, 0U);
        ASSERT_GT(f->gpu.ticks.size(), 1U);
        double const interval = 1000. * (f->gpu.ticks.back() - f->gpu.ticks.front()) / f->gpu.frequency;
        gpu += interval;
        intervals.push_back(interval);
        cpu += (f->record_end_ns - f->record_begin_ns) * 1e-6;
        cull += f->timings.stage(Stage::Culling);
        auto const& p = f->workload.detail_pages;
        selection += p.preparation.select_ms;
        uploads += p.uploads;
        bytes += p.staging_bytes;
        if (p.feedback_refresh) {
            ++refreshes;
            EXPECT_LE(p.feedback_age_frames, 4U);
        }
        if (p.unmet_pages) {
            ++unmet;
            unmet_ms += interval;
        }
        if (p.unmet_pages && !p.resident) {
            ++pinned;
            pinned_ms += interval;
        }
    }
    auto const memory = device.gpu_memory_snapshot();
    std::ranges::sort(draws);
    std::ranges::sort(intervals);
    auto const p95 = (steps * 95 + 99) / 100 - 1;
    std::cout << std::format(
        "Route outstanding_start={} outstanding_end={} unmet_frames={} unmet_gpu_ms={:.3f} draw_p95_ms={:.3f} gpu_p95_ms={:.3f}\n",
        outstanding(start), outstanding(end), unmet, unmet_ms, draws.at(p95), intervals.at(p95));
    std::cout << std::format(
        "Demand frames={} issued={} accepted={} expired={} superseded={} invalid={} mean_age={:.2f} max_age={} refreshes={} cpu_votes={} gpu_votes={} uploads={} staged_bytes={} pinned_only={} pinned_gpu_ms={:.3f} draw_ms={:.3f} record_ms={:.3f} select_ms={:.3f} gpu_ms={:.3f} cull_ms={:.3f} backing={} peak={} ranges={} peak_ranges={}\n",
        steps, end.issued - start.issued, accepted, end.expired - start.expired, end.superseded - start.superseded,
        end.invalid - start.invalid, double(end.age_frames - start.age_frames) / std::max<std::uint64_t>(1, accepted),
        end.maximum_age_frames, refreshes, end.cpu_requests - start.cpu_requests, end.gpu_requests - start.gpu_requests, uploads, bytes,
        pinned, pinned_ms, elapsed / steps, cpu / steps, selection / steps, gpu / steps, cull / steps, memory.backing_bytes,
        memory.residency.peak_backing_bytes, memory.total.allocated_bytes, memory.total.peak_allocated_bytes);
}

TEST(RendererGeometryComparisonGpu, SharedDemandFourWayReplacement) {
    using namespace renderer;
    using Group = graphics::MemorySubsystem;
    graphics::Device device(test::validation());
    Renderer         moving(device, test::shader_assets());
    moving.resize(width, height);
    auto  world = textured_grid();
    auto& grid = world.sections.front();
    grid.material.base_color_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 255)})});
    auto other = grid;
    other.id = 13;
    auto distinct = std::make_shared<assets::MeshAsset>(*grid.mesh);
    distinct->vertices.front().uv.x = .25F;
    other.mesh = distinct;
    test::set_translation(other, {40, 0, 0});
    other.bounds = test::bounds(other);
    world.sections.push_back(other);
    world.bounds = {{-8, -8, -1}, {48, 8, 1}};
    auto& far_view = world.camera;
    far_view.position.z = -24;
    far_view.vertical_fov_degrees = 60;
    auto near_view = far_view;
    near_view.position = {40, 0, -4};
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.recover_mesh_detail = false;
    frame.mesh_page_budget_kib = 256;
    frame.material_mip_upload_kib = 4096;
    moving.set_interactive_world(world, frame);
    moving.draw(far_view, frame);
    settle_pages(moving, far_view, frame);
    for (unsigned i = 0; i < 4; ++i)
        moving.draw(far_view, frame);
    ASSERT_GT(moving.material_mips().resident_mip, 0U);
    ASSERT_GT(moving.mesh_lods().paging.resident, 0U);

    // The second view grows a local shadow atlas and replaces the TLAS
    // and BLAS. Large atlas and instance streams use the copy queue,
    // leaving direct slots for the old draws and the page replacement.
    auto const level = scene::open_scene(test::lab_level("Cornell.tscene"));
    auto       expanded = scene::extract_render_world(level.document, level.assets);
    ASSERT_EQ(expanded.lights.size(), 2U);
    auto room = expanded;
    room.lights.pop_back();
    auto extra = expanded.sections.front();
    for (unsigned i = 0; i < 512; ++i) {
        extra.id = 9001 + i;
        if (i == 511)
            extra.mesh = world.sections.front().mesh;
        test::set_translation(extra, {100 + float(i % 32), float(i / 32), 0});
        extra.bounds = test::bounds(extra);
        expanded.sections.push_back(extra);
    }
    expanded.bounds = {{-100, -100, -100}, {200, 100, 100}};
    auto maps = frame_options(level.render_settings);
    maps.technique = Technique::Hard;
    maps.ambient_occlusion = maps.ray_ambient_occlusion = true;
    auto rays = maps;
    rays.technique = Technique::RayTraced;
    rays.ray_build.gpu_binary = false;
    auto const frames = std::array{maps, rays};
    Renderer   fixed(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, rays.ray_geometry_mode, rays.ray_build);
    fixed.resize(160, 120);
    fixed.set_capture_world(room, frames);
    fixed.draw(room.camera, rays);
    ASSERT_TRUE(fixed.frame_plan().trace_local_shadows);
    fixed.draw(room.camera, maps);
    auto const layers = fixed.local_shadow_pages().resident_pages;
    ASSERT_GT(layers, 0U);
    auto const old = fixed.capture_linear().pixels;
    device.wait_idle();
    auto const base = device.gpu_memory_snapshot();
    auto       policy = base.residency.policy;
    policy.backing_limit_bytes = base.backing_bytes;
    device.set_residency_policy(policy);
    EXPECT_THROW(fixed.set_capture_world(expanded, frames), graphics::GpuResourceOutOfMemory);
    fixed.draw(room.camera, maps);
    EXPECT_EQ(fixed.capture_linear().pixels, old);
    device.set_residency_policy(base.residency.policy);
    moving.prepare(far_view, frame);
    fixed.prepare(room.camera, maps);
    device.wait_idle();
    graphics::GpuMemorySnapshot live, held;
    std::uint64_t               challenge_bytes = 0;
    auto const                  challenge = [&] {
        return graphics::create_buffer(device.native(), challenge_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                       L"Shadow allocation probe", Group::Shadows);
    };
    constexpr std::array groups{Group::MeshPages, Group::Materials, Group::RayTracing, Group::Shadows};
    test::run_with_gpu_held(device, [&] {
        device.begin();
        moving.record(far_view, frame);
        fixed.record(room.camera, maps);
        device.submit(false);
        EXPECT_TRUE(fixed.frame_plan().pass(Stage::LocalShadows).required);
        EXPECT_TRUE(fixed.frame_plan().executes(Stage::Occlusion));
        EXPECT_TRUE(fixed.frame_plan().effective.ray_ambient_occlusion);
        auto const fence = device.last_submission();
        live = device.gpu_memory_snapshot();
        policy.backing_limit_bytes = live.backing_bytes + (64ULL << 20);
        device.set_residency_policy(policy);
        auto const stats = fixed.set_capture_world(expanded, frames);
        EXPECT_TRUE(stats.ray_tlas_rebuilt);
        EXPECT_TRUE(stats.ray_blas_uploaded);
        moving.prepare(near_view, frame);
        held = device.gpu_memory_snapshot();
        EXPECT_FALSE(device.submission_complete(fence));
        EXPECT_GT(moving.material_mips().pending, 0U);
        ASSERT_FALSE(moving.mesh_page_uploads().empty());
        EXPECT_EQ(moving.mesh_page_uploads().front().source, 1U);
        for (auto group : groups) {
            auto const  before = live.subsystem(group).allocated_bytes;
            auto const& current = held.subsystem(group);
            EXPECT_GT(before, 0U);
            EXPECT_GT(current.allocated_bytes, before) << int(group);
            EXPECT_GT(current.pending_retirement_bytes, 0U) << int(group);
        }
        EXPECT_LE(held.backing_bytes, policy.backing_limit_bytes);
        EXPECT_GT(held.backing_bytes, live.backing_bytes);
        // One more committed range would fit in the original headroom.
        // It must fail during replacement and fit again after retirement
        // under precisely the same device ceiling.
        challenge_bytes = policy.backing_limit_bytes - held.backing_bytes + (64ULL << 10);
        ASSERT_GT(challenge_bytes, 16ULL << 20);
        EXPECT_THROW(static_cast<void>(challenge()), graphics::GpuResourceOutOfMemory);
        EXPECT_EQ(device.gpu_memory_snapshot().backing_bytes, held.backing_bytes);
        EXPECT_FALSE(device.submission_complete(fence));
    });
    device.wait_idle();
    moving.draw(near_view, frame);
    EXPECT_EQ(moving.material_mips().resident_mip, 0U);
    EXPECT_EQ(moving.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 13U);
    fixed.draw(expanded.camera, maps);
    EXPECT_GT(fixed.local_shadow_pages().resident_pages, layers);
    fixed.draw(expanded.camera, rays);
    EXPECT_TRUE(fixed.frame_plan().trace_local_shadows);
    device.wait_idle();
    auto const retired = device.gpu_memory_snapshot();
    for (auto group : groups) {
        auto const& current = retired.subsystem(group);
        EXPECT_EQ(current.pending_retirement_bytes, 0U);
        EXPECT_LT(current.allocated_bytes, held.subsystem(group).allocated_bytes) << int(group);
        std::cout << std::format("Domain {} before={} overlap={} retiring={} after={}\n",
                                 graphics::memory_subsystem_names[static_cast<std::size_t>(group)], live.subsystem(group).allocated_bytes,
                                 held.subsystem(group).allocated_bytes, held.subsystem(group).pending_retirement_bytes,
                                 current.allocated_bytes);
    }
    std::cout << std::format("Four-way backing before={} overlap={} after={} peak={}\n", live.backing_bytes, held.backing_bytes,
                             retired.backing_bytes, retired.residency.peak_backing_bytes);
    ASSERT_GT(challenge_bytes, 0U);
    auto retry = challenge();
    ASSERT_TRUE(retry);
    EXPECT_LE(device.gpu_memory_snapshot().backing_bytes, policy.backing_limit_bytes);
    device.set_residency_policy(base.residency.policy);
}

TEST(RendererGeometryComparisonGpu, SharedDemandPreservesOffscreenCaster) {
    using namespace renderer;
    using Group = graphics::MemorySubsystem;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         moving(device, test::shader_assets(), resources), fixed(device, test::shader_assets(), resources);
    moving.resize(width, height);
    fixed.resize(width, height);
    auto world = textured_grid();
    world.camera.position.z = -24;
    world.camera.vertical_fov_degrees = 60;
    world.camera.far_distance_m = 60;
    auto& grid = world.sections.front();
    grid.casts_shadows = false;
    grid.material.base_color_texture.image = std::make_shared<assets::ImageAsset const>(
        assets::ImageAsset{platform::encode_texture_png({512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 255)})});
    auto& light = world.lights.front();
    light.properties.direction = {.70710678F, 0, -.70710678F};
    light.properties.shadows = true;
    light.properties.intensity = 4;
    // A second chart at x=40 needs a distinct detail allocation after a
    // camera cut. Keep texture identity so only geometry changes there.
    auto other = grid;
    other.id = 13;
    auto distinct = std::make_shared<assets::MeshAsset>(*grid.mesh);
    distinct->vertices.front().uv.x = .25F;
    other.mesh = distinct;
    test::set_translation(other, {40, 0, 0});
    other.bounds = test::bounds(other);
    world.sections.push_back(other);
    // A third pageable relief lies outside both cameras, crossing the
    // center light segment at x=14. Its nearest edge is beyond x=12.
    auto& caster = world.sections.emplace_back(test::section(99));
    auto  blocker = std::make_shared<assets::MeshAsset>(*world.sections.front().mesh);
    blocker->vertices.front().uv.x = .75F;
    caster.mesh = blocker;
    caster.material.double_sided = true;
    test::set_scale(caster, {.2F, .2F, .2F});
    test::set_translation(caster, {14, 0, -14});
    caster.bounds = test::bounds(caster);
    world.bounds = {{-8, -8, -16}, {49, 8, 1}};
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.recover_mesh_detail = false;
    frame.mesh_page_budget_kib = 1;
    frame.material_mip_upload_kib = 4096;
    auto shadow = frame;
    shadow.technique = Technique::Hard;
    shadow.diffuse_indirect = scene::DiffuseIndirect::Probes;
    shadow.shadow_receiver = ShadowReceiverRequest{width / 2, height / 2, 0};
    auto camera = world.camera;
    fixed.set_interactive_world(world, shadow);
    fixed.draw(camera, shadow);
    settle_pages(fixed, camera, shadow);
    auto check_shadow = [&](bool blocked) {
        fixed.draw(world.camera, shadow);
        auto const sample = fixed.shadow_receiver(*shadow.shadow_receiver);
        ASSERT_TRUE(sample && sample->receiver);
        EXPECT_EQ(sample->receiver->entity, 12U);
        EXPECT_EQ(sample->source, ReceiverSource::Map);
        EXPECT_EQ(sample->sample.visibility, blocked ? 0.F : 1.F);
        auto ray = shadow;
        ray.technique = Technique::RayTraced;
        ray.shadow_receiver.reset();
        select_frame_output(ray, Output::ShadowVisibility);
        fixed.draw(world.camera, ray);
        ASSERT_EQ(fixed.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
        auto const visibility = fixed.capture_linear(Output::ShadowVisibility);
        ASSERT_EQ(visibility.pixels.size(), width * height * 4U);
        EXPECT_EQ(visibility.pixels.at(4 * (width * (height / 2) + width / 2)), blocked ? 0.F : 1.F);
        auto const hit = fixed.trace_shadow_segment({0, 0, -.2F}, {20, 0, -20.2F});
        EXPECT_EQ(hit.status, blocked ? ShadowSegmentStatus::Blocked : ShadowSegmentStatus::Clear);
        if (blocked)
            EXPECT_EQ(hit.entity, 99U);
    };
    ASSERT_NO_FATAL_FAILURE(check_shadow(true));
    moving.set_interactive_world(world, frame);
    moving.set_viewport_focused(true);
    moving.draw(camera, frame);
    settle_pages(moving, camera, frame);
    device.wait_idle();
    for (unsigned i = 0; i < 4; ++i)
        moving.draw(camera, frame);
    ASSERT_GT(moving.material_mips().resident_mip, 0U);
    auto const trace = moving.capture_geometry_trace();
    unsigned   outside = 0;
    for (auto const& row : trace.rows) {
        if (row.key.entity == 99 && row.key.page) {
            ++outside;
            EXPECT_EQ(row.winning_pixels, 0U);
            EXPECT_EQ(row.residency, scene::PageResidency::Pinned);
        }
    }
    EXPECT_EQ(outside, 8U);
    auto const base = device.gpu_memory_snapshot();
    for (auto group : {Group::MeshPages, Group::Materials, Group::RayTracing, Group::Shadows}) {
        ASSERT_GT(base.subsystem(group).allocated_bytes, 0U) << int(group);
    }
    auto policy = base.residency.policy;
    policy.backing_limit_bytes = base.backing_bytes;
    device.set_residency_policy(policy);
    device.set_streaming_allocation_limit(base.streaming.allocated_bytes);
    frame.mesh_page_budget_kib = 256;
    camera.position.x += .005F;
    camera.vertical_fov_degrees = 12.F;
    moving.draw(camera, frame);
    std::cout << std::format("Mip requested={} resident={} blocked={}\n", moving.material_mips().requested_mip,
                             moving.material_mips().resident_mip, moving.material_mips().gpu_admission_blocked);
    EXPECT_EQ(moving.material_mips().requested_mip, 0U);
    EXPECT_GT(moving.material_mips().gpu_admission_blocked, 0U);
    ASSERT_GT(moving.mesh_lods().paging.device_denied, 0U);
    EXPECT_EQ(moving.mesh_lods().paging.resident, 0U);
    auto const draw_fixed = [&] { fixed.draw(world.camera, shadow, FrameExecution::Queued); };
    ASSERT_NO_FATAL_FAILURE(demand_route(moving, device, camera, frame, 12, draw_fixed));
    // The narrow view lies wholly inside the first grid. A single lost
    // region anywhere in the pinned cut leaves a detectable hole.
    auto const unbroken = [](auto const& image) { return std::ranges::all_of(image.pixels, [](auto id) { return id == 12U; }); };
    EXPECT_TRUE(unbroken(moving.capture_surface_ids()));
    EXPECT_LE(device.gpu_memory_snapshot().backing_bytes, base.backing_bytes);
    device.set_residency_policy(base.residency.policy);
    ASSERT_NO_FATAL_FAILURE(check_shadow(true));
    device.set_streaming_allocation_limit(base.streaming.limit_bytes);
    camera.position.x += 12 * (2.F / 60);
    camera.yaw -= .12F;
    ASSERT_NO_FATAL_FAILURE(demand_route(moving, device, camera, frame, 12, draw_fixed, .01F));
    EXPECT_GT(moving.mesh_lods().paging.resident, 0U);
    EXPECT_EQ(moving.material_mips().resident_mip, 0U);
    EXPECT_TRUE(unbroken(moving.capture_surface_ids()));
    EXPECT_EQ(fixed.mesh_lods().paging.resident, 0U);
    ASSERT_NO_FATAL_FAILURE(check_shadow(true));
    auto const after = device.gpu_memory_snapshot();
    std::cout << std::format("Shared before={} after={} peak={} mesh={} materials={} rays={} shadows={} peak_mesh={}\n", base.backing_bytes,
                             after.backing_bytes, after.residency.peak_backing_bytes, base.subsystem(Group::MeshPages).allocated_bytes,
                             base.subsystem(Group::Materials).allocated_bytes, base.subsystem(Group::RayTracing).allocated_bytes,
                             base.subsystem(Group::Shadows).allocated_bytes, after.subsystem(Group::MeshPages).peak_allocated_bytes);
    // Replace the active detail with a different source while both readers
    // are in flight. Sample actual held ranges before releasing the fence.
    graphics::GpuMemorySnapshot held;
    camera.position.x += 12 * (2.F / 60);
    camera.yaw += .12F;
    test::run_with_gpu_held(device, [&] {
        fixed.draw(world.camera, shadow, FrameExecution::Queued);
        moving.draw(camera, frame, FrameExecution::Queued);
        auto const fence = device.last_submission();
        camera.position.x = 40;
        moving.prepare(camera, frame);
        EXPECT_GT(moving.mesh_lods().paging.resident, 0U);
        ASSERT_FALSE(moving.mesh_page_uploads().empty());
        EXPECT_EQ(moving.mesh_page_uploads().front().source, 1U);
        held = device.gpu_memory_snapshot();
        EXPECT_GT(held.streaming.allocated_bytes, after.streaming.allocated_bytes);
        EXPECT_GT(held.streaming.pending_retirement_bytes, 0U);
        EXPECT_FALSE(device.submission_complete(fence));
    });
    device.wait_idle();
    auto const retired = device.gpu_memory_snapshot();
    EXPECT_EQ(retired.streaming.pending_retirement_bytes, 0U);
    EXPECT_LT(retired.streaming.allocated_bytes, held.streaming.allocated_bytes);
    std::cout << std::format("Replacement backing={} held={} retired={} streaming={} pending={} remaining={}\n", after.backing_bytes,
                             held.backing_bytes, retired.backing_bytes, held.streaming.allocated_bytes,
                             held.streaming.pending_retirement_bytes, retired.streaming.allocated_bytes);
    moving.draw(camera, frame);
    EXPECT_EQ(moving.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 13U);
    ASSERT_NO_FATAL_FAILURE(check_shadow(true));
    // Move the only blocker away. A constant black or stale map fails.
    test::set_translation(caster, {14, 6, -14});
    caster.bounds = test::bounds(caster);
    fixed.set_interactive_world(world, shadow);
    ASSERT_NO_FATAL_FAILURE(check_shadow(false));
}

// Local Lab is mutable and is never a dependency of the default suite.
// Run explicitly with TAJS_DEMAND_SCENE set to a native Scene path.
TEST(RendererGeometryComparisonGpu, DISABLED_LabDemandRoute) {
    using namespace renderer;
    wchar_t*    raw = nullptr;
    std::size_t length = 0;
    ASSERT_EQ(_wdupenv_s(&raw, &length, L"TAJS_DEMAND_SCENE"), 0);
    std::unique_ptr<wchar_t, decltype(&std::free)> path(raw, std::free);
    ASSERT_TRUE(path);
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(1280, 720);
    auto const opened = scene::open_scene(path.get());
    auto       world = scene::extract_render_world(opened.document, opened.assets);
    ASSERT_FALSE(world.sections.empty());
    auto const lo = world.bounds.min, hi = world.bounds.max;
    auto const extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    ASSERT_GT(extent, 0.F);
    auto& eye = world.camera;
    eye = {};
    eye.vertical_fov_degrees = 60;
    eye.position = {(lo.x + hi.x) * .5F, (lo.y + hi.y) * .5F, lo.z - extent};
    eye.far_distance_m = extent * 5;
    eye.near_distance_m = extent * .001F;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .05F;
    frame.recover_mesh_detail = false;
    frame.mesh_page_budget_kib = 256;
    frame.material_mip_upload_kib = 4096;
    view.set_interactive_world(world, frame);
    view.draw(eye, frame);
    settle_pages(view, eye, frame);
    for (unsigned i = 0; i < 12; ++i)
        view.draw(eye, frame);
    auto const& pages = view.mesh_lods().paging;
    auto const  ids = view.capture_surface_ids().pixels;
    auto const  covered = std::ranges::count_if(ids, [](auto id) { return id != 0; });
    std::cout << std::format("Lab sections={} extent={} pages={} candidates={} requested={} resident={} unmet={} covered={}\n",
                             world.sections.size(), extent, pages.pages, pages.watched_pages, pages.requested, pages.resident,
                             pages.unmet_pages, covered);
    ASSERT_GT(covered, 0);
    ASSERT_GT(pages.watched_pages, 0U);
    ASSERT_GT(pages.unmet_pages, 0U);
    ASSERT_NO_FATAL_FAILURE(demand_route(view, device, eye, frame, 96));
    ASSERT_GT(view.page_demand().gpu_requests, 0U);
    // Replay outside the timing interval. Compare the real delayed cut
    // with both a settled cut at this budget and an unpaged source draw.
    Renderer source(device, test::shader_assets());
    source.resize(1280, 720);
    auto exact = frame;
    exact.gpu_geometry = exact.mesh_cluster_culling = exact.gpu_frustum_culling = false;
    exact.static_mesh_lod_error_pixels = 0;
    exact.mesh_page_budget_kib = 0;
    source.set_capture_world(world, {&exact, 1});
    view.draw(eye, frame);
    for (unsigned i = 0; i < 6; ++i)
        view.draw(eye, frame);
    auto pose = eye;
    for (unsigned i = 1; i <= 96; ++i) {
        advance(pose, -.01F);
        view.draw(pose, frame, FrameExecution::Queued);
        if (i % 24)
            continue;
        device.wait_idle();
        view.collect_diagnostics();
        auto const  delayed = view.capture_visibility().depth;
        auto const  ids = view.capture_source_hits();
        auto const  trace = view.capture_geometry_trace();
        std::size_t pinned = 0, detail = 0;
        for (auto const& row : trace.rows) {
            if (row.residency == scene::PageResidency::Pinned)
                pinned += row.winning_pixels;
            if (row.residency == scene::PageResidency::Detail)
                detail += row.winning_pixels;
        }
        for (unsigned j = 0; j < 6; ++j)
            view.draw(pose, frame);
        auto const settled = view.capture_visibility().depth;
        auto const settled_ids = view.capture_source_hits();
        source.draw(pose, exact);
        ASSERT_EQ(source.mesh_lods().paging.page_rows, 0U);
        auto const reference = source.capture_visibility().depth;
        auto const truth = source.capture_source_hits();
        ASSERT_EQ(delayed.size(), 1280 * 720 * sizeof(float));
        ASSERT_EQ(reference.size(), delayed.size());
        ASSERT_EQ(settled.size(), delayed.size());
        ASSERT_EQ(truth.size(), 1280 * 720U);
        ASSERT_EQ(ids.size(), truth.size());
        ASSERT_EQ(settled_ids.size(), truth.size());
        auto const depth = [&](auto const& bytes, std::size_t pixel) {
            float d;
            std::memcpy(&d, bytes.data() + pixel * sizeof(float), sizeof(float));
            double const n = pose.near_distance_m, f = pose.far_distance_m;
            return n * f / (f - double(d) * (f - n));
        };
        std::vector<double> errors;
        unsigned            missing = 0, extra = 0, wrong = 0, lag = 0, visible = 0;
        for (std::size_t k = 0; k < truth.size(); ++k) {
            visible += truth[k].entity != 0;
            missing += truth[k].entity && !ids[k].entity;
            extra += !truth[k].entity && ids[k].entity;
            wrong += truth[k].entity && ids[k].entity && ids[k].entity != truth[k].entity;
            lag += ids[k].entity != settled_ids[k].entity || depth(delayed, k) != depth(settled, k);
            if (truth[k].entity && truth[k].entity == ids[k].entity && truth[k].primitive == ids[k].primitive)
                errors.push_back(std::abs(depth(delayed, k) - depth(reference, k)));
        }
        ASSERT_FALSE(errors.empty());
        std::ranges::sort(errors);
        std::cout << std::format(
            "Quality step={} source_pixels={} pinned={} detail={} missing={} extra={} wrong_entity={} changed_after_settle={} depth_pairs={} depth_p95_m={:.6f} max_m={:.6f}\n",
            i, visible, pinned, detail, missing, extra, wrong, lag, errors.size(), errors[(errors.size() * 95 + 99) / 100 - 1],
            errors.back());
    }
}

TEST(RendererGeometryComparisonGpu, MovingCameraTransfersDemandBetweenSurfaces) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto  world = textured_grid();
    auto& left = world.sections.front();
    auto  right = left;
    right.id = 13;
    auto mesh = std::make_shared<assets::MeshAsset>(*left.mesh);
    mesh->vertices.front().uv.x = .5F;
    right.mesh = mesh;
    test::set_translation(left, {-12, 0, 0});
    test::set_translation(right, {12, 0, 0});
    left.bounds = test::bounds(left);
    right.bounds = test::bounds(right);
    world.sections.push_back(right);
    world.bounds = {{-20, -8, -1}, {20, 8, 1}};
    auto& eye = world.camera;
    eye.position.z = -24;
    eye.yaw = -.5F;
    eye.vertical_fov_degrees = 20;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 256;
    frame.recover_mesh_detail = false;
    viewer.set_interactive_world(world, frame);
    viewer.draw(eye, frame);
    settle_pages(viewer, eye, frame);
    // The center ray crosses x=-13.1 then x=16.4 at z=0. At either
    // endpoint the opposite sheet is entirely outside the frustum.
    auto check = [&](unsigned entity) {
        EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), entity);
        auto const trace = viewer.capture_geometry_trace();
        unsigned   funded = 0;
        for (auto const& row : trace.rows)
            if (row.residency == scene::PageResidency::Detail) {
                EXPECT_EQ(row.key.entity, entity);
                ++funded;
                EXPECT_GT(row.winning_pixels, 0U);
            }
        EXPECT_EQ(funded, 1U);
    };
    ASSERT_NO_FATAL_FAILURE(check(12));
    auto const first = viewer.last_recorded_frame_id();
    ASSERT_NO_FATAL_FAILURE(demand_route(viewer, device, eye, frame, 100, {}, .01F));
    auto const frames = viewer.diagnostics_history(first);
    EXPECT_TRUE(std::ranges::any_of(frames, [](auto const& f) {
        auto const& p = f->workload.detail_pages;
        return p.feedback_refresh && p.uploads && p.staging_bytes;
    }));
    ASSERT_NO_FATAL_FAILURE(check(13));
}

TEST(RendererGeometryComparisonGpu, MovingCameraConsumesBoundedFeedback) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = textured_grid();
    world.camera.position.z = -24.F;
    world.camera.vertical_fov_degrees = 60.F;
    FrameOptions frame;
    frame.technique = Technique::Off;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    frame.recover_mesh_detail = false;
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    viewer.set_interactive_world(world, frame);
    auto camera = world.camera;
    viewer.draw(camera, frame);
    settle_pages(viewer, camera, frame);
    device.wait_idle();
    ASSERT_EQ(viewer.mesh_page_requests().size(), 8U);
    // Two different poses queued behind a real fence. Both must draw the
    // pinned surface. The first result is two frames old when we next select.
    test::run_with_gpu_held(device, [&] {
        for (unsigned step = 1; step <= 2; ++step) {
            camera.position.z = -24.F + .01F * step;
            viewer.draw(camera, frame, FrameExecution::Queued);
            EXPECT_FALSE(device.submission_complete(device.last_submission()));
            EXPECT_TRUE(viewer.mesh_page_uploads().empty());
        }
    });
    device.wait_idle();
    device.collect_diagnostics();
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 12U);
    // All eight groups are visible. At fixed scale and lens, the largest
    // error / nearest depth at the issuing pose wins. No CPU LOD selector.
    auto const mesh = world.sections.front().mesh;
    auto const pages = assets::partition_virtual_geometry(mesh, assets::virtual_geometry_product(mesh, assets::derived_data_options()), 32);
    ASSERT_EQ(pages.pages.size(), 8U);
    auto const winner = std::ranges::max_element(pages.pages, {}, [](auto const& p) { return p.error(1) / (23.99 + p.bounds.min.z); });
    frame.mesh_page_budget_kib = static_cast<unsigned>((winner->bytes(0) + 1023) / 1024);
    camera.position.z += .01F;
    viewer.draw(camera, frame);
    auto const& cut = viewer.latest_completed_frame()->workload.detail_pages;
    EXPECT_TRUE(cut.feedback_refresh);
    EXPECT_EQ(cut.feedback_age_frames, 2U);
    EXPECT_EQ(cut.gpu_requests, 8U);
    EXPECT_EQ(cut.cpu_requests, 0U);
    EXPECT_EQ(cut.resident, 1U);
    ASSERT_EQ(viewer.mesh_page_uploads().size(), 1U);
    EXPECT_EQ(viewer.mesh_page_uploads().front().group, static_cast<unsigned>(winner - pages.pages.begin()));
    auto const trace = viewer.capture_geometry_trace();
    auto const expected = static_cast<unsigned>(winner - pages.pages.begin()) + 1U;
    auto const detail = std::ranges::find_if(trace.rows, [expected](auto const& row) { return row.key.page == expected; });
    ASSERT_NE(detail, trace.rows.end());
    EXPECT_EQ(detail->residency, scene::PageResidency::Detail);
    EXPECT_GT(detail->winning_pixels, 0U);
    EXPECT_EQ(std::ranges::count(trace.rows, scene::PageResidency::Detail, &GeometryTraceRow::residency), 1);
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 12U);
}

TEST(RendererGeometryComparisonGpu, MovingCameraRejectsOldRequests) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = textured_grid();
    auto             camera = world.camera;
    camera.position.z = -24.F;
    world.camera = camera;
    FrameOptions frame;
    frame.technique = Technique::Off;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    frame.recover_mesh_detail = false;
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    viewer.set_interactive_world(world, frame);
    viewer.draw(camera, frame);
    settle_pages(viewer, camera, frame);
    ASSERT_FALSE(viewer.mesh_page_requests().empty());
    // A three-slot queue can surface completion just after preparation.
    // The fourth frame must still be allowed to consume that result.
    for (unsigned i = 0; i < 6; ++i) {
        viewer.prepare(camera, frame);
    }
    for (unsigned i = 0; i < 3; ++i) {
        viewer.draw(camera, frame);
    }
    camera.position.x = .001F;
    viewer.draw(camera, frame);
    ASSERT_EQ(viewer.latest_completed_frame()->workload.detail_pages.feedback_age_frames, 4U);
    viewer.set_interactive_world(world, frame);
    camera = world.camera;
    viewer.draw(camera, frame);
    settle_pages(viewer, camera, frame);
    // Keep the request unused past the age bound.
    auto const start = viewer.page_demand();
    for (unsigned i = 0; i < 4; ++i)
        viewer.draw(camera, frame);
    camera.position.x = .10F;
    viewer.draw(camera, frame);
    EXPECT_EQ(viewer.page_demand().expired, start.expired + 1);
    EXPECT_EQ(viewer.page_demand().accepted, start.accepted);
    EXPECT_FALSE(viewer.mesh_page_requests().empty());
    // Both positions fit the original cut but are 20 cm apart.
    camera.position.x = -.10F;
    viewer.draw(camera, frame);
    EXPECT_EQ(viewer.page_demand().expired, start.expired + 2);
    EXPECT_EQ(viewer.page_demand().accepted, start.accepted);
    // A discontinuous cut faces empty space. An old on-screen request
    // would publish detail with this larger budget.
    camera.yaw = 3.14159265F;
    frame.mesh_page_budget_kib = 256;
    viewer.draw(camera, frame);
    EXPECT_EQ(viewer.page_demand().superseded, start.superseded + 1);
    EXPECT_EQ(viewer.mesh_lods().paging.requested, 0U);
    EXPECT_TRUE(viewer.mesh_page_uploads().empty());
    EXPECT_TRUE(viewer.mesh_page_requests().empty());

    // The replacement uses the same entity, source and page ordinals.
    // A late answer for the former placement must not fund the new one.
    frame.mesh_page_budget_kib = 1;
    camera = world.camera;
    viewer.draw(camera, frame);
    device.wait_idle();
    auto const previous = viewer.page_demand();
    camera.position.x = .01F;
    test::run_with_gpu_held(device, [&] {
        viewer.draw(camera, frame, FrameExecution::Queued);
        auto const fence = device.last_submission();
        auto&      section = world.sections.front();
        test::set_translation(section, {200, 0, 0});
        section.bounds = world.bounds = test::bounds(section);
        world.camera = camera;
        viewer.set_interactive_world(world, frame);
        EXPECT_FALSE(device.submission_complete(fence));
    });
    device.wait_idle();
    EXPECT_EQ(viewer.page_demand().superseded, previous.superseded + 1);
    frame.mesh_page_budget_kib = 256;
    viewer.draw(camera, frame);
    EXPECT_EQ(viewer.mesh_lods().paging.watched_pages, 8U);
    EXPECT_EQ(viewer.mesh_lods().paging.requested, 0U);
    EXPECT_TRUE(viewer.mesh_page_uploads().empty());
    EXPECT_TRUE(viewer.mesh_page_requests().empty());
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 0U);
}

TEST(RendererGeometryComparisonGpu, FeedbackRetriesAtRest) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = textured_grid();
    auto&            camera = world.camera;
    camera.position.z = -24;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    frame.recover_mesh_detail = false;
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    viewer.set_interactive_world(world, frame);
    viewer.draw(camera, frame);
    settle_pages(viewer, camera, frame);
    ASSERT_FALSE(viewer.mesh_page_requests().empty());
    auto const first = viewer.page_demand();
    for (unsigned i = 0; i < 6; ++i)
        viewer.draw(camera, frame);
    EXPECT_GT(viewer.page_demand().issued, first.issued);
    EXPECT_GT(viewer.page_demand().expired, first.expired);
    EXPECT_FALSE(viewer.mesh_page_requests().empty());
    // Force a new table after warming the mandatory visibility resources.
    viewer.set_interactive_world(world, frame);
    viewer.prepare(camera, frame);
    auto const base = device.gpu_memory_snapshot();
    auto       policy = base.residency.policy;
    auto const group = graphics::MemorySubsystem::Visibility;
    policy.budgets[static_cast<std::size_t>(group)].hard_bytes = base.subsystem(group).allocated_bytes;
    auto const before = viewer.page_demand();
    device.set_residency_policy(policy);
    viewer.draw(camera, frame);
    device.set_residency_policy(base.residency.policy);
    ASSERT_GT(device.gpu_memory_snapshot().residency.denied[static_cast<std::size_t>(group)],
              base.residency.denied[static_cast<std::size_t>(group)]);
    ASSERT_GT(viewer.mesh_lods().paging.watched_pages, 0U);
    ASSERT_EQ(viewer.page_demand().issued, before.issued);
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 12U);
    frame.mesh_page_budget_kib = 2;
    viewer.draw(camera, frame);
    ASSERT_GT(viewer.page_demand().issued, before.issued);
    ASSERT_FALSE(viewer.mesh_page_requests().empty());
    auto const recovered = viewer.page_demand();
    frame.mesh_page_budget_kib = 256;
    viewer.draw(camera, frame);
    EXPECT_EQ(viewer.page_demand().cpu_requests, recovered.cpu_requests);
    EXPECT_GT(viewer.page_demand().gpu_requests, recovered.gpu_requests);
    EXPECT_GT(viewer.mesh_lods().paging.resident, 0U);
}

TEST(RendererGeometryComparisonGpu, StationaryCameraRequestsMissingPages) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = textured_grid();
    world.camera.position.z = -24.F;
    world.camera.vertical_fov_degrees = 60.F;
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    frame.recover_mesh_detail = false; // Retained source geometry would bypass the missing page entirely.
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    settle_pages(viewer, world.camera, frame);
    auto const& status = viewer.mesh_lods().paging;
    ASSERT_GT(status.pages, 1U);
    ASSERT_EQ(status.resident, 0U);
    ASSERT_EQ(status.unmet_pages, status.pages);
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 12U);
    EXPECT_EQ(status.watched_pages, status.pages);
    auto const source = world.sections.front().mesh;
    auto const pages =
        assets::partition_virtual_geometry(source, assets::virtual_geometry_product(source, assets::derived_data_options()), 32);
    auto const requests = viewer.mesh_page_requests();
    ASSERT_EQ(requests.size(), pages.pages.size());
    // All eight bounds are inside the frustum. At this pose nearest
    // depth is 24 + min Z. The 60 degree lens has focal length h*sqrt(3)/2
    // and the identity placement has Frobenius bound sqrt(3).
    double const focal = std::hypot(height * std::sqrt(3.) / 2., std::hypot(width, height) / 2.);
    for (unsigned i = 0; i < requests.size(); ++i) {
        auto const& page = pages.pages[i];
        auto const& request = requests[i];
        EXPECT_EQ(request.source, 0U);
        EXPECT_EQ(request.group, i);
        EXPECT_EQ(request.level, 0U);
        auto const ratio = page.error(1) * focal * std::sqrt(3.) / ((24. + page.bounds.min.z) * .001);
        EXPECT_NEAR(request.priority, ratio, ratio * 1e-5);
    }
    // Increasing only the payload budget must consume this request, even
    // without a camera turn. Hold physical admission for one more frame.
    auto const best = std::ranges::max_element(requests, {}, &MeshPageRequest::priority)->group;
    frame.mesh_page_budget_kib = static_cast<unsigned>((pages.pages[best].bytes(0) + 1023U) / 1024U);
    // A zero heap growth limit can still reuse a free pooled range.
    auto const streaming = device.gpu_memory_snapshot().streaming;
    ASSERT_GT(streaming.allocated_bytes, 0U);
    device.set_streaming_allocation_limit(streaming.allocated_bytes);
    viewer.draw(world.camera, frame);
    EXPECT_TRUE(viewer.latest_completed_frame()->workload.detail_pages.feedback_refresh);
    EXPECT_GT(viewer.mesh_lods().paging.device_denied, 0U);
    EXPECT_EQ(viewer.mesh_lods().paging.resident, 0U);
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 12U);
    device.set_streaming_allocation_limit(streaming.limit_bytes);
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_page_uploads().size(), 1U);
    EXPECT_EQ(viewer.mesh_page_uploads().front().group, best);
    EXPECT_EQ(viewer.mesh_lods().paging.resident, 1U);
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), 12U);
    // A queued turn must not publish a request before completion. Replacing
    // the World in the meantime invalidates the old ordinal namespace.
    auto turned = world.camera;
    turned.yaw = .05F;
    auto const prior_batches = viewer.page_demand();
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        viewer.draw(turned, frame, FrameExecution::Queued);
        EXPECT_TRUE(viewer.mesh_page_requests().empty());
        auto empty = test::world();
        empty.camera = turned;
        viewer.set_interactive_world(empty, frame);
        EXPECT_FALSE(device.submission_complete(device.last_submission()));
    });
    device.wait_idle();
    viewer.draw(turned, frame);
    EXPECT_GT(viewer.page_demand().superseded, prior_batches.superseded);
    EXPECT_TRUE(viewer.mesh_page_requests().empty());
    EXPECT_TRUE(viewer.mesh_page_uploads().empty());
    EXPECT_FALSE(viewer.latest_completed_frame()->workload.detail_pages.feedback_refresh);
}

TEST(RendererGeometryComparisonGpu, CompetingPageRequestsUseCommonErrorUnits) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = textured_grid();
    world.camera.position.z = -24.F;
    world.camera.far_distance_m = 1000.F;
    auto near_row = world.sections.front();
    near_row.id = 99;
    auto distinct = std::make_shared<assets::MeshAsset>(*near_row.mesh);
    distinct->vertices.front().uv.x = .33F;
    near_row.mesh = distinct;
    test::set_translation(world.sections.front(), {0, 0, 300});
    world.sections.front().bounds = test::bounds(world.sections.front());
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 1;
    frame.recover_mesh_detail = false;
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    settle_pages(viewer, world.camera, frame);
    auto const streaming = device.gpu_memory_snapshot().streaming;
    ASSERT_GT(streaming.allocated_bytes, 0U);
    device.set_streaming_allocation_limit(streaming.allocated_bytes);
    // Only the distant source has a pinned table. The nearer copy is
    // temporarily exact and must compete via CPU prediction on recovery.
    world.sections.push_back(near_row);
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    settle_pages(viewer, world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().paging.routing.paged, 1U);
    ASSERT_EQ(viewer.mesh_lods().paging.routing.admission, 1U);
    ASSERT_FALSE(viewer.mesh_page_requests().empty());
    for (auto const& request : viewer.mesh_page_requests())
        ASSERT_EQ(request.source, 0U);
    // Both grids have identical positions and errors. At 24 m versus
    // 324 m the near grid must win the single funded subtree.
    auto const& demand = viewer.mesh_lods().paging;
    ASSERT_GT(demand.requested, 0U);
    frame.mesh_page_budget_kib = static_cast<unsigned>((demand.requested_bytes / demand.requested + 1023) / 1024);
    device.set_streaming_allocation_limit(streaming.limit_bytes);
    viewer.draw(world.camera, frame);
    ASSERT_TRUE(viewer.latest_completed_frame()->workload.detail_pages.feedback_refresh);
    ASSERT_EQ(viewer.mesh_lods().paging.resident, 1U);
    auto const uploads = viewer.mesh_page_uploads();
    auto const leaf = std::ranges::find(uploads, 0U, &MeshPageUploadRange::level);
    ASSERT_NE(leaf, uploads.end());
    EXPECT_EQ(leaf->source, 1U);
}

TEST(RendererGeometryComparisonGpu, RequestCapacityIncludesLastPlacement) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = textured_grid();
    world.camera.position.z = -24.F;
    world.camera.vertical_fov_degrees = 60;
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    frame.recover_mesh_detail = false;
    // Only the last placement contributes. The eight distinct groups fit in
    // one dispatch dimension even though the row count exceeds 65,535.
    constexpr unsigned placement_count = 8193;
    auto const         row = world.sections.front();
    world.sections.resize(placement_count, row);
    for (unsigned i = 0; i < world.sections.size(); ++i) {
        auto& section = world.sections[i];
        section.id = i + 1;
        test::set_translation(section, {i + 1 == placement_count ? 0.F : 100.F, 0, 0});
        section.bounds = test::bounds(section);
    }
    world.bounds.max.x = 108;
    {
        RenderResources resources(device);
        MeshLodCache    dense(&resources);
        auto const      control = dense.select(world, world.camera, width, height, frame, {}, 0.F, true);
        ASSERT_TRUE(control.status.resident_instances);
        EXPECT_EQ(control.status.paging.watched_pages, 0U);
    }
    // Fit the compact page ranges while denying the dense instance path's
    // larger reservation. The fixture needs to exercise page feedback.
    device.set_optional_growth_limit(assets::mesh_geometry_bytes(*row.mesh));
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    settle_pages(viewer, world.camera, frame);
    auto const& pages = viewer.mesh_lods().paging;
    ASSERT_FALSE(viewer.mesh_lods().resident_instances);
    ASSERT_EQ(pages.watched_pages, placement_count * 8U) << mesh_page_fallback_name(pages.fallback);
    ASSERT_EQ(pages.routing.paged, placement_count);
    ASSERT_FALSE(pages.feedback_overflow);
    auto const requests = viewer.mesh_page_requests();
    ASSERT_EQ(requests.size(), 8U);
    for (unsigned i = 0; i < 8; ++i) {
        EXPECT_EQ(requests[i].group, i);
        EXPECT_EQ(requests[i].source, 0U);
    }
    EXPECT_EQ(viewer.capture_surface_ids().pixels.at(width * (height / 2) + width / 2), placement_count);
    frame.mesh_page_budget_kib = 256;
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.mesh_lods().paging.gpu_requests, 8U);
    EXPECT_EQ(viewer.mesh_lods().paging.cpu_requests, 0U);
    EXPECT_GT(viewer.mesh_lods().paging.resident, 0U);
}

TEST(RendererGeometryComparisonGpu, PageRequestDispatchCrossesDimensionLimit) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    FrustumCulling   culling(device, test::shader_assets());
    auto             frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_frustum_culling = true;
    auto const plan = make_frame_plan(frame, {.has_instances = true, .wave_operations = device.capabilities().wave_operations});
    ASSERT_EQ(culling.poll_pipeline(resources, plan, true, true).state, PipelinePreparation::State::Ready);

    constexpr unsigned page_count = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION + 1U;
    auto               feedback = std::make_shared<PageFeedback>();
    feedback->candidates.resize(page_count, {{7.F, -.1F, .1F}, {8.F, .1F, .2F}});
    feedback->candidates.back() = {{-.1F, -.1F, .1F}, {.1F, .1F, .2F}};
    for (unsigned i = 0; i < page_count; ++i)
        feedback->ranges.push_back({i, 1, i / 16, i % 16, 2.F, 0});

    DirectX::XMFLOAT4X4 projection;
    DirectX::XMStoreFloat4x4(&projection, DirectX::XMMatrixIdentity());
    culling.record_feedback(device.begin(), feedback, projection, {0, 0, 1, 0}, .01F, false);
    device.submit(true);
    ASSERT_TRUE(feedback->ready);
    ASSERT_EQ(feedback->requests.size(), 1U);
    ASSERT_EQ(feedback->missing.size(), 1U);
    auto const& request = feedback->requests.front();
    EXPECT_EQ(request.source, 4095U);
    EXPECT_EQ(request.group, 15U);
    EXPECT_EQ(request.level, 0U);
    EXPECT_FLOAT_EQ(request.priority, 2.F);

    auto overflow = std::make_shared<PageFeedback>();
    overflow->candidates = feedback->candidates;
    overflow->ranges = feedback->ranges;
    overflow->candidates.push_back(feedback->candidates.back());
    overflow->ranges.push_back({page_count, 1, 4096U, 0, 2.F, 0});
    culling.record_feedback(device.begin(), overflow, projection, {0, 0, 1, 0}, .01F, false);
    device.submit(true);
    EXPECT_TRUE(overflow->unavailable);
    EXPECT_FALSE(overflow->pending);
    EXPECT_FALSE(overflow->readback);
}

TEST(RendererGeometryComparisonGpu, VisiblePagesOutrankTurnPrefetch) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = textured_grid();
    world.camera.position.z = -24.F;
    world.camera.vertical_fov_degrees = 60.F;
    auto& peripheral = world.sections.front();
    auto  center = peripheral;
    // Give the two competing page sources different immutable attributes.
    auto distinct = std::make_shared<assets::MeshAsset>(*peripheral.mesh);
    distinct->vertices.front().uv.x = .33F;
    center.mesh = distinct;
    center.id = 99;
    world.camera.far_distance_m = 1000.F;
    test::set_translation(center, {0, 0, 300});
    center.bounds = test::bounds(center);
    test::set_translation(peripheral, {30, 0, 0});
    peripheral.bounds = test::bounds(peripheral);
    world.sections.push_back(center);
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    auto const pinned = cache.select(world, world.camera, width, height, frame);
    auto const requests = pinned.status.paging.requested;
    ASSERT_GT(requests, 1U);
    ASSERT_EQ(requests, pinned.choices.at(1).pages->size());
    {
        SCOPED_TRACE("fixed pages distinguish the current view from speculative turns");
        auto fixed = frame;
        fixed.gpu_geometry = false;
        MeshLodCache fixed_cache(&resources);
        auto const   visible = fixed_cache.select(world, world.camera, width, height, fixed);
        auto const   window = fixed_cache.select(world, world.camera, width, height, fixed, {}, MeshLodWindow::turn_radians);
        EXPECT_GT(window.status.paging.requested, visible.status.paging.requested);
        EXPECT_GT(visible.status.paging.unmet_pages, 0U);
        EXPECT_EQ(window.status.paging.unmet_pages, visible.status.paging.unmet_pages);
        auto const maps =
            fixed_cache.select(world, world.camera, width, height, fixed, {}, MeshLodWindow::turn_radians, false, {.shadow_maps = true});
        EXPECT_TRUE(maps.choices.at(0).pages);
        EXPECT_FALSE(maps.choices.at(1).pages);
        EXPECT_EQ(maps.status.paging.routing.recovered, 1U);
        EXPECT_EQ(maps.status.paging.unmet_pages, 0U);
    }
    frame.mesh_page_budget_kib = static_cast<unsigned>((pinned.status.paging.requested_bytes / requests + 1023) / 1024);
    auto const turn = cache.select(world, world.camera, width, height, frame, {}, MeshLodWindow::turn_radians);
    ASSERT_GT(turn.status.paging.requested, requests);
    ASSERT_EQ(turn.status.paging.resident, 1U);
    EXPECT_EQ(*turn.choices.at(0).pages, *pinned.choices.at(0).pages);
    EXPECT_NE(*turn.choices.at(1).pages, *pinned.choices.at(1).pages);
    Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    settle_pages(viewer, world.camera, frame);
    ASSERT_GT(viewer.mesh_lods().paging.watched_pages, 0U);
    // Turning within the cached window first draws a complete coarse
    // replacement. Its completed GPU draw requests admission next frame.
    auto moved = world.camera;
    moved.yaw += .12F;
    auto test_cut = cache.select(world, moved, width, height, frame, {}, MeshLodWindow::turn_radians);
    ASSERT_EQ(test_cut.uploads.size(), 1U);
    ASSERT_EQ(test_cut.uploads.front().source, 0U);
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        viewer.draw(moved, frame, FrameExecution::Queued);
        viewer.prepare(moved, frame);
        EXPECT_TRUE(viewer.mesh_page_uploads().empty());
        EXPECT_FALSE(device.submission_complete(device.last_submission()));
    });
    device.wait_idle();
    device.collect_diagnostics();
    auto const gpu_requests = viewer.mesh_page_requests();
    ASSERT_FALSE(gpu_requests.empty());
    auto const winner = std::ranges::max_element(gpu_requests, {}, &MeshPageRequest::priority);
    ASSERT_EQ(winner->source, 0U);
    ASSERT_EQ(winner->level, 0U);
    ASSERT_GT(winner->priority, 1.F);
    auto const requested_group = winner->group;
    EXPECT_EQ(requested_group, test_cut.uploads.front().group);
    auto const proxy = viewer.capture_surface_ids();
    EXPECT_TRUE(std::ranges::any_of(proxy.pixels, [](auto id) { return id == 12U; }));
    viewer.draw(moved, frame);
    ASSERT_TRUE(viewer.latest_completed_frame()->workload.detail_pages.feedback_refresh);
    ASSERT_EQ(viewer.mesh_page_uploads().size(), 1U);
    EXPECT_EQ(viewer.mesh_page_uploads().front().source, 0U);
    EXPECT_EQ(viewer.mesh_page_uploads().front().group, requested_group);
    viewer.draw(moved, frame);
    EXPECT_TRUE(viewer.mesh_page_uploads().empty());
    EXPECT_FALSE(viewer.latest_completed_frame()->workload.detail_pages.feedback_refresh);
}

TEST(RendererGeometryComparisonGpu, TiledPageReusesDisjointHeapRanges) {
    using namespace graphics;
    Device device(test::validation());
    if (device.capabilities().tiled_resources == D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED)
        GTEST_SKIP() << "Requires reserved buffers";
    constexpr UINT64 tile = D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;
    constexpr auto   state = D3D12_RESOURCE_STATE_COMMON;
    constexpr auto   pages = MemorySubsystem::MeshPages;
    auto const       single_tile = buffer_description(tile, D3D12_RESOURCE_FLAG_NONE);
    auto const       large = buffer_description(3 * tile - 16, D3D12_RESOURCE_FLAG_NONE);
    // Seed a pool, exhaust contiguous space and return three isolated tiles.
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> live;
    live.push_back(create_buffer(device.native(), tile, D3D12_HEAP_TYPE_DEFAULT, state));
    device.set_optional_growth_limit(0);
    while (live.size() < 1024) {
        auto slot = create_optional_resource(device, single_tile, state, L"Fill heap", MemorySubsystem::General);
        if (!slot)
            break;
        live.push_back(std::move(slot));
    }
    ASSERT_LT(live.size(), 1024U);
    ASSERT_GE(live.size(), 7U);
    live[1].Reset();
    live[3].Reset();
    auto request = [&](bool sparse) {
        return create_optional_resource(device, large, state, L"Page under pressure", pages, nullptr, nullptr, nullptr, sparse);
    };
    EXPECT_FALSE(request(true));
    live[5].Reset();
    EXPECT_FALSE(request(false));
    auto const before = device.gpu_memory_snapshot();
    auto       page = request(true);
    ASSERT_TRUE(page);
    auto const after = device.gpu_memory_snapshot();
    EXPECT_EQ(reserved_buffer_tiles(*page.Get()), 3U);
    EXPECT_EQ(after.backing_bytes, before.backing_bytes);
    EXPECT_EQ(after.subsystem(pages).allocated_bytes, before.subsystem(pages).allocated_bytes + 3 * tile);
    EXPECT_EQ(after.admission.charged_bytes, 0U);
    std::vector<unsigned> payload(large.Width / sizeof(unsigned));
    std::iota(payload.begin(), payload.end(), 77U);
    StaticBufferUpload const upload{.bytes = std::as_bytes(std::span(payload)),
                                    .final_state = D3D12_RESOURCE_STATE_COPY_SOURCE,
                                    .subsystem = pages,
                                    .destination = page.Get()};
    auto const               uploaded = upload_static_buffers(device, std::span(&upload, 1U));
    ASSERT_EQ(uploaded.at(0), page);
    auto  readback = create_buffer(device.native(), large.Width, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto& list = device.begin();
    list.CopyBufferRegion(readback.Get(), 0, page.Get(), 0, large.Width);
    device.submit(true);
    D3D12_RANGE const range{0, static_cast<size_t>(large.Width)}, empty{0, 0};
    void*             data = nullptr;
    ASSERT_TRUE(SUCCEEDED(readback->Map(0, &range, &data)));
    EXPECT_TRUE(std::equal(payload.begin(), payload.end(), static_cast<unsigned const*>(data)));
    readback->Unmap(0, &empty);
}

TEST(RendererGeometryComparisonGpu, FragmentedHierarchyKeepsExactSource) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = textured_grid();
    auto&            section = world.sections.front();
    auto             islands = std::make_shared<assets::MeshAsset>(*section.mesh);
    islands->indices.clear();
    // Disconnected triangles cannot be reduced while preserving open boundaries.
    for (unsigned y = 0; y < 128; y += 2)
        for (unsigned x = 0; x < 128; x += 2) {
            unsigned const i = y * 129 + x;
            islands->indices.insert(islands->indices.end(), {i, i + 129, i + 1});
        }
    section.mesh = islands;
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = 1.F;
    frame.mesh_page_budget_kib = 1024;
    for (float z : {-7.F, -80.F}) {
        world.camera.position.z = z;
        auto const selection = cache.select(world, world.camera, width, height, frame);
        EXPECT_EQ(selection.status.paging.routing.fragmented, 1U);
        EXPECT_EQ(selection.choices.at(0).mesh, islands);
        EXPECT_FALSE(selection.choices.at(0).pages);
        EXPECT_TRUE(selection.uploads.empty());
    }
}

TEST(RendererGeometryComparisonGpu, StreamedHierarchyReplacesOnlyFundedPage) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = textured_grid();
    world.camera.position.z = -24.F;
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    auto       select = [&] { return cache.select(world, world.camera, width, height, frame); };
    auto const pinned = select();
    ASSERT_TRUE(pinned.choices.at(0).pages);
    auto const& initial = *pinned.choices[0].pages;
    ASSERT_GT(initial.size(), 1U);
    EXPECT_EQ(pinned.status.paging.resident, 0U);
    auto const requests = pinned.status.paging.requested;
    ASSERT_EQ(requests, initial.size());
    frame.mesh_page_budget_kib = static_cast<unsigned>((pinned.status.paging.requested_bytes / requests + 1023) / 1024);
    auto const promoted = select();
    ASSERT_EQ(promoted.uploads.size(), 1U);
    ASSERT_EQ(promoted.status.paging.resident, 1U);
    auto const  promoted_index = promoted.uploads.front().group;
    auto const& detailed = *promoted.choices[0].pages;
    for (size_t i = 0; i < initial.size(); ++i) {
        if (i == promoted_index) {
            ASSERT_NE(initial[i]->resource, detailed[i]->resource);
            ASSERT_TRUE(detailed[i]->clusters);
            EXPECT_GT(detailed[i]->clusters->clusters.back().refine_below_w, 0.F);
        } else
            EXPECT_EQ(initial[i], detailed[i]);
    }
    EXPECT_TRUE(select().uploads.empty());
    frame.static_mesh_lod_error_pixels *= 2.F;
    auto const changed = select();
    EXPECT_TRUE(changed.uploads.empty());
    auto const& current = changed.choices.front().pages->at(promoted_index);
    auto const& old = detailed[promoted_index];
    ASSERT_EQ(current->resource, old->resource);
    EXPECT_FLOAT_EQ(current->clusters->clusters.back().refine_below_w, .5F * old->clusters->clusters.back().refine_below_w);
    frame.mesh_page_budget_kib = 1;
    auto const evicted = select();
    EXPECT_TRUE(evicted.uploads.empty());
    // Pinned geometry is immutable. The ancestor carrier needs new
    // command thresholds after the lens error change, even on eviction.
    auto verify_pinned = [&](auto const& selection, float scale) {
        EXPECT_TRUE(selection.uploads.empty());
        auto const& fallback = *selection.choices.front().pages;
        ASSERT_EQ(fallback.size(), initial.size());
        for (std::size_t i = 0; i < fallback.size(); ++i) {
            ASSERT_EQ(fallback[i]->resource, initial[i]->resource);
            ASSERT_EQ(fallback[i]->mesh, initial[i]->mesh);
            if (initial[i]->clusters && initial[i]->clusters->ancestor_count) {
                EXPECT_FLOAT_EQ(fallback[i]->clusters->clusters.back().refine_below_w,
                                scale * initial[i]->clusters->clusters.back().refine_below_w);
            } else
                EXPECT_EQ(fallback[i], initial[i]);
        }
    };
    ASSERT_NO_FATAL_FAILURE(verify_pinned(evicted, .5F));
    EXPECT_TRUE(detailed[promoted_index]->resource);

    // Restore the original cut while both prior publications remain alive.
    // The immutable draw can reuse its still-live backing without another transfer.
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = static_cast<unsigned>((pinned.status.paging.requested_bytes / requests + 1023) / 1024);
    auto const restored = select();
    ASSERT_EQ(restored.status.paging.cook_hits, 1U);
    EXPECT_LE(restored.status.paging.cached_payload_bytes, 2U * 1024U * 1024U);
    auto const& returned = restored.choices.front().pages->at(promoted_index);
    EXPECT_EQ(returned->mesh, old->mesh);
    EXPECT_EQ(returned->clusters, old->clusters);
    EXPECT_EQ(returned->resource, old->resource);
    EXPECT_EQ(restored.status.paging.live_reuses, 1U);
    EXPECT_EQ(restored.status.paging.committed_bytes, promoted.status.paging.committed_bytes);
    EXPECT_EQ(restored.status.paging.staging_bytes, 0U);
    EXPECT_TRUE(restored.uploads.empty());
    frame.mesh_page_budget_kib = 1;
    ASSERT_NO_FATAL_FAILURE(verify_pinned(select(), 1.F));

    // All placements share one refinement threshold. A large offscreen
    // sibling must not leave the visible placement with an unfunded GPU cut.
    frame.mesh_page_budget_kib = 16384;
    frame.static_mesh_lod_error_pixels = 100.F;
    auto const single_placement = select();
    auto       large = world.sections.front();
    large.id = 99;
    test::set_scale(large, {10000.F, 10000.F, 10000.F});
    test::set_translation(large, {1000000.F, 0, 0});
    large.bounds = test::bounds(large);
    world.sections.push_back(large);
    auto const shared = select();
    EXPECT_GT(shared.status.paging.requested, single_placement.status.paging.requested);
    EXPECT_EQ(shared.status.paging.resident, shared.status.paging.requested);
    std::ranges::reverse(world.sections);
    auto const reversed = select();
    EXPECT_EQ(reversed.status.paging.requested, shared.status.paging.requested);
    EXPECT_TRUE(reversed.uploads.empty());
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, QueuedReliefPageTransitions) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(1920, 1080);
    auto world = scene::geometry_fixture("geo-relief");
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .5F;
    frame.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
    frame.mesh_page_budget_kib = 256;
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    settle_pages(viewer, world.camera, frame);
    auto const           initial = viewer.capture_linear(Output::Depth);
    auto                 camera = world.camera;
    constexpr std::array route{-6.F, -3.F, 0.F, 6.F, 3.F, 0.F};
    std::size_t          uploads = 0, recycled = 0, pending = 0;
    for (unsigned cycle = 0; cycle < 13; ++cycle) {
        for (auto position : route) {
            camera.position.x = position;
            viewer.camera_moved();
            for (unsigned hold = 0; hold < 2; ++hold) {
                bool const busy = !device.submission_complete(device.last_submission());
                viewer.draw(camera, frame, FrameExecution::Queued);
                auto const& pages = viewer.mesh_lods().paging;
                ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry);
                ASSERT_LE(pages.resident_bytes, 256U * 1024U);
                ASSERT_LE(pages.spare_bytes, 1024U * 1024U);
                ASSERT_LE(pages.recycled_buffers, pages.uploads);
                if (cycle >= 3) {
                    uploads += pages.uploads;
                    recycled += pages.recycled_buffers;
                    pending += busy;
                }
            }
        }
    }
    device.wait_idle();
    EXPECT_GT(uploads, 0U);
    EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, initial.pixels);
    std::cout << "queued relief frames=120 prior_pending=" << pending << " uploads=" << uploads << " recycled=" << recycled << '\n';
}

TEST(RendererGeometryComparisonGpu, RetiredPageReusableDuringUnrelatedSubmission) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(640, 360);
    auto world = scene::geometry_fixture("geo-relief");
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .5F;
    frame.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
    frame.mesh_page_budget_kib = 256;
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    settle_pages(viewer, world.camera, frame);
    auto const initial = viewer.capture_linear(Output::Depth);
    auto       other = world.camera;
    other.position.x = 6.F;
    viewer.camera_moved();
    viewer.draw(other, frame);
    ASSERT_EQ(viewer.mesh_lods().paging.uploads, 1U);
    if (!viewer.mesh_lods().paging.spare_bytes)
        GTEST_SKIP() << "No spare backing available on this device or budget";
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        viewer.draw(other, frame, FrameExecution::Queued);
        auto const queued = device.last_submission();
        viewer.camera_moved();
        viewer.prepare(world.camera, frame);
        EXPECT_FALSE(device.submission_complete(queued));
        EXPECT_EQ(viewer.mesh_lods().paging.recycled_buffers, 1U);
        EXPECT_EQ(viewer.mesh_lods().paging.uploads, 1U);
    });
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, initial.pixels);
}

TEST(RendererGeometryComparisonGpu, StreamedHierarchyReturnsBeforeRetirement) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(640, 360);
    auto world = scene::geometry_fixture("geo-relief");
    auto frame = geometry_fixture_options(Output::SurfaceId);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .5F;
    frame.mesh_page_budget_kib = 256;
    viewer.set_capture_world(world, {&frame, 1});
    auto other = world.camera;
    other.position.x = 6.F;
    viewer.draw(world.camera, frame);
    auto const initial = viewer.capture_linear(Output::Depth);
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        viewer.draw(world.camera, frame, FrameExecution::Queued);
        viewer.prepare(other, frame);
        EXPECT_EQ(viewer.mesh_lods().paging.recycled_buffers, 0U);
        EXPECT_EQ(viewer.mesh_lods().paging.resident, 1U);
        EXPECT_GT(viewer.mesh_lods().paging.staging_bytes, 0U);
        viewer.prepare(world.camera, frame);
        EXPECT_EQ(viewer.mesh_lods().paging.recycled_buffers, 0U);
        EXPECT_EQ(viewer.mesh_lods().paging.resident, 1U);
    });
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, initial.pixels);
    viewer.draw(other, frame);
    EXPECT_NE(viewer.capture_linear(Output::Depth).pixels, initial.pixels);
    auto const retained = viewer.mesh_lods().paging.spare_bytes;
    EXPECT_LE(retained, 1024U * 1024U);
    viewer.draw(world.camera, frame);
    auto const& pages = viewer.mesh_lods().paging;
    if (retained && pages.uploads)
        EXPECT_EQ(pages.recycled_buffers, 1U);
    EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, initial.pixels);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.mesh_lods().paging.recycled_buffers, 0U);
    EXPECT_EQ(viewer.mesh_lods().paging.staging_bytes, 0U);
}

TEST(RendererGeometryComparisonGpu, BackgroundCookDropsObsoleteSources) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     cache(&resources);
    auto             world = textured_grid();
    FrameOptions     frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 16384;
    auto select = [&] { return cache.select(world, world.camera, width, height, frame, {}, 0.F, true); };
    auto first = select();
    ASSERT_EQ(first.status.paging.pending_sources, 1U);
    EXPECT_EQ(first.choices.front().mesh, world.sections.front().mesh);
    EXPECT_FALSE(first.choices.front().pages);
    auto replacement = std::make_shared<assets::MeshAsset>(*world.sections.front().mesh);
    replacement->vertices.front().uv.x = .33F;
    world.sections.front().mesh = replacement;
    for (unsigned i = 0; i < 32; ++i) {
        auto row = world.sections.front();
        row.id = 100 + i;
        // Each job needs distinct content to exercise the cook batch limit.
        auto distinct = std::make_shared<assets::MeshAsset>(*replacement);
        distinct->vertices.front().uv.x = float(i + 1) / 64;
        row.mesh = distinct;
        world.sections.push_back(std::move(row));
    }
    auto next = select();
    ASSERT_EQ(next.status.paging.pending_sources, world.sections.size());
    EXPECT_EQ(next.choices.front().mesh, replacement);
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool       partial = false;
    while (next.status.paging.pending_sources && std::chrono::steady_clock::now() < deadline) {
        if (cache.cooks_ready()) {
            next = select();
            partial |= next.status.paging.pending_sources > 0 && next.status.paging.pending_sources < world.sections.size();
        } else
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(next.status.paging.pending_sources, 0U);
    EXPECT_TRUE(partial);
    for (size_t i = 0; i < world.sections.size(); ++i) {
        ASSERT_TRUE(next.choices[i].pages);
        EXPECT_EQ(next.choices[i].source, world.sections[i].mesh.get());
    }
    EXPECT_FALSE(cache.cooks_ready());
}

TEST(RendererGeometryComparisonGpu, SecondReaderUsesPreparedPageHierarchy) {
    using namespace renderer;
    graphics::Device device(test::validation());
    RenderResources  resources(device);
    MeshLodCache     first(&resources), second(&resources);
    auto             world = textured_grid();
    FrameOptions     frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    frame.recover_mesh_detail = false;
    auto const select = [&](MeshLodCache& cache) { return cache.select(world, world.camera, width, height, frame, {}, 0.F, true); };
    auto       warm = select(first);
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (warm.status.paging.pending_sources && std::chrono::steady_clock::now() < deadline) {
        if (first.cooks_ready())
            warm = select(first);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(warm.status.paging.pending_sources, 0U);
    ASSERT_EQ(warm.status.paging.routing.paged, 1U);
    ASSERT_TRUE(warm.choices.front().pages);

    auto const reused = select(second);
    ASSERT_EQ(reused.status.paging.pending_sources, 0U);
    ASSERT_EQ(reused.status.paging.routing.paged, 1U);
    ASSERT_TRUE(reused.choices.front().pages);
    EXPECT_EQ(*reused.choices.front().pages, *warm.choices.front().pages);
    EXPECT_EQ(reused.status.paging.uploads, 0U);
}

static void settle_pages(renderer::Renderer& viewer, scene::Camera const& camera, renderer::FrameOptions const& frame) {
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (viewer.mesh_lods().paging.pending_sources && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        viewer.draw(camera, frame);
    }
    ASSERT_EQ(viewer.mesh_lods().paging.pending_sources, 0U);
}

TEST(RendererGeometryComparisonGpu, CrossPageCommandOverflow) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets()), reference(device, test::shader_assets());
    viewer.resize(512, 256);
    reference.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto control = geometry_fixture_options(Output::SurfaceId);
    reference.set_capture_world(world, {&control, 1});
    reference.draw(world.camera, control);
    auto const exact = reference.capture_source_hits();
    auto const depth = reference.capture_linear(Output::Depth);
    // Saturate the indirect range allowance while staying within page rows.
    // Keep one placement visible so even a partial substitution changes depth.
    constexpr unsigned placements = 512;
    auto const         original = world.sections.front();
    for (unsigned i = 1; i < placements; ++i) {
        auto copy = original;
        copy.id = i + 1;
        test::set_translation(copy, {32.F * i, 0, 0});
        copy.bounds = test::bounds(copy);
        world.bounds.max.x = copy.bounds.max.x;
        world.sections.push_back(copy);
    }
    auto frame = control;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = 128.F;
    frame.mesh_page_budget_kib = 32768;
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    ASSERT_NO_FATAL_FAILURE(settle_pages(viewer, world.camera, frame));
    ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry);
    auto const& pages = viewer.mesh_lods().paging;
    ASSERT_EQ(pages.resident, 8U);
    ASSERT_EQ(pages.page_rows, placements * 8U);
    auto const decisions = viewer.capture_culling_decisions();
    std::cout << "overflow candidates=" << viewer.mesh_lods().cluster_instances << " commands=" << decisions.rows.size() << '\n';
    ASSERT_GT(viewer.mesh_lods().cluster_instances, pages.page_rows);
    ASSERT_EQ(decisions.rows.size(), pages.page_rows);
    unsigned triangles = 0;
    for (auto const& d : decisions.rows) {
        ASSERT_EQ(d.first_index, 0U);
        ASSERT_EQ(d.submitted, d.source_row % placements == 0);
        if (d.submitted)
            triangles += d.index_count / 3;
    }
    EXPECT_EQ(triangles, original.mesh->indices.size() / 3);
    EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, depth.pixels);
    EXPECT_EQ(viewer.capture_source_hits(), exact);

    // Eviction makes the smaller forest admissible again. Returning detail
    // must revoke all upper commands without leaving stale indirect ranges.
    frame.mesh_page_budget_kib = 1;
    viewer.draw(world.camera, frame);
    ASSERT_EQ(viewer.mesh_lods().paging.resident, 0U);
    ASSERT_TRUE(viewer.mesh_lods().paging.preparation.page_patch);
    auto const reduced = viewer.capture_culling_decisions();
    ASSERT_EQ(reduced.rows.size(), viewer.mesh_lods().cluster_instances);
    ASSERT_EQ(std::ranges::count(reduced.rows, true, &CullingDecision::submitted), 1);
    auto const winner = std::ranges::find(reduced.rows, true, &CullingDecision::submitted);
    EXPECT_EQ(winner->source_row, 0U);
    EXPECT_GT(winner->first_index, 0U);

    frame.mesh_page_budget_kib = 32768;
    viewer.draw(world.camera, frame);
    ASSERT_TRUE(viewer.mesh_lods().paging.preparation.page_patch);
    ASSERT_EQ(viewer.mesh_lods().paging.resident, 8U);
    EXPECT_EQ(viewer.capture_culling_decisions().rows.size(), placements * 8U);
    EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, depth.pixels);
    EXPECT_EQ(viewer.capture_source_hits(), exact);
}

using CutRange = std::array<unsigned, 3>;

// The CPU control draws one concatenated index buffer. Translate its
// winning triangle back to a page row and page-local primitive.
static void check_cut_winners(renderer::Renderer& viewer, renderer::Renderer& reference, std::span<CutRange const> ranges) {
    using namespace renderer;
    std::vector<std::array<unsigned, 2>> faces;
    for (auto const& [row, first, count] : ranges) {
        ASSERT_EQ(count % 3, 0U);
        for (unsigned i = 0; i < count; i += 3)
            faces.push_back({row + 1, (first + i) / 3});
    }
    auto const expected = reference.capture_linear(Output::VisibilityRow);
    auto const actual = viewer.capture_linear(Output::VisibilityRow);
    ASSERT_EQ(actual.pixels.size(), expected.pixels.size());
    unsigned covered = 0;
    for (std::size_t i = 0; i < actual.pixels.size(); i += 4) {
        if (expected.pixels[i] == 0.F) {
            ASSERT_EQ(actual.pixels[i], 0.F);
            continue;
        }
        ++covered;
        auto const face = static_cast<unsigned>(expected.pixels[i + 1]);
        ASSERT_LT(face, faces.size());
        ASSERT_EQ(actual.pixels[i], float(faces[face][0])) << i / 4;
        ASSERT_EQ(actual.pixels[i + 1], float(faces[face][1])) << i / 4;
        ASSERT_EQ(actual.pixels[i + 2], expected.pixels[i + 2]) << i / 4;
    }
    EXPECT_GT(covered, 0U);
}

// Compare the global cut to GPU draws as near and far subtrees exchange
// sides of a single pixel-error threshold. All bounds stay in the frustum.
static void check_mixed_cut(renderer::Renderer& viewer, renderer::Renderer& reference, scene::RenderWorldSnapshot world,
                            renderer::FrameOptions frame, assets::VirtualGeometry const& geometry, std::span<unsigned const> owner,
                            std::span<unsigned const> offset, std::span<unsigned const> cursor) {
    using namespace renderer;
    using namespace DirectX;
    auto const& groups = geometry.groups;
    auto&       camera = world.camera;
    camera.projection_kind = scene::CameraProjection::Perspective;
    constexpr unsigned w = 512, h = 256;
    auto const         transform = XMLoadFloat4x4(&world.sections.front().transform);
    float const        focal = geometry_focal_pixels(camera, w, h) * geometry_transform_scale(transform);
    auto const         pose = [&](float yaw) {
        camera.yaw = yaw;
        camera.position = {-18.F * std::sin(yaw), 0, -18.F * std::cos(yaw)};
        XMFLOAT4 clip{};
        XMStoreFloat4(&clip, XMMatrixTranspose(transform * camera.view() * camera.projection(float(w) / h)).r[3]);
        return clip;
    };
    auto const                 start = pose(.65F);
    std::vector<float>         thresholds;
    std::vector<unsigned>      upper_offset(groups.size());
    std::array<unsigned, 9>    pinned_count{};
    unsigned                   upper_indices = 0;
    std::vector<unsigned char> pinned(groups.size(), 1);
    for (unsigned i = 0; i < groups.size(); ++i) {
        auto const& g = groups[i];
        if (owner[i] != ~0U) {
            if (g.parent != ~0U && owner[g.parent] == owner[i])
                pinned[i] = 0;
            else
                pinned_count[owner[i]] = g.index_count;
            continue;
        }
        upper_offset[i] = upper_indices;
        upper_indices += g.index_count;
        if (g.parent != ~0U) {
            auto const nearest = start.x * g.min.x + start.z * g.min.z + start.w;
            thresholds.push_back(g.error_m * focal / nearest);
        }
    }
    ASSERT_EQ(thresholds.size(), 2U);
    float const mixed_error = (thresholds.front() + thresholds.back()) * .5F;
    auto        control = geometry_fixture_options(Output::VisibilityRow);
    struct Scenario {
        unsigned budget;
        float    error;
        bool     force_refinement;
    };
    // A detail page is the atomic residency unit. With a tight tolerance all
    // leaves are demanded, but seven subtrees must stop at their pinned roots.
    for (auto [budget, error, force_refinement] : std::array{Scenario{32768U, mixed_error, false}, Scenario{1U, mixed_error, false},
                                                             Scenario{256U, .00001F, true}, Scenario{32768U, .00001F, true}}) {
        unsigned first_parent = ~0U;
        frame.static_mesh_lod_error_pixels = error;
        frame.mesh_page_budget_kib = budget;
        for (float yaw : {.65F, 0.F, -.65F, .65F}) {
            SCOPED_TRACE(yaw);
            SCOPED_TRACE(budget);
            auto const clip = pose(yaw);
            viewer.camera_moved();
            viewer.draw(camera, frame);
            ASSERT_EQ(viewer.mesh_lods().paging.resident, budget == 1 ? 0U : budget == 256 ? 1U : 8U);
            ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry);
            std::array<bool, 9> detail{};
            detail.fill(budget == 32768);
            if (budget == 256) {
                // Derive the residency mask from backing alone, independently
                // of which command won or how many triangles were submitted.
                auto const              backing = viewer.capture_linear(Output::PageResidency);
                std::array<unsigned, 9> states{};
                for (std::size_t pixel = 0; pixel < backing.pixels.size(); pixel += 4) {
                    auto const page = static_cast<unsigned>(backing.pixels[pixel + 1]);
                    if (!page)
                        continue;
                    ASSERT_LT(page, states.size());
                    auto const state = static_cast<unsigned>(backing.pixels[pixel]);
                    ASSERT_TRUE(state == unsigned(scene::PageResidency::Pinned) || state == unsigned(scene::PageResidency::Detail));
                    ASSERT_TRUE(!states[page] || states[page] == state);
                    states[page] = state;
                    detail[page] = state == unsigned(scene::PageResidency::Detail);
                }
                ASSERT_EQ(std::ranges::count(states, unsigned(scene::PageResidency::Pinned)), 7);
                ASSERT_EQ(std::ranges::count(detail, true), 1);
            }
            auto resident = pinned;
            for (unsigned i = 0; i < groups.size(); ++i)
                if (owner[i] != ~0U && detail[owner[i]])
                    resident[i] = 1;
            auto const cut = assets::select_geometry_cut(geometry, clip, focal, error, resident);
            if (force_refinement) {
                auto const demand = assets::select_geometry_cut(geometry, clip, focal, error);
                ASSERT_TRUE(std::ranges::all_of(demand, [&](unsigned i) { return groups[i].error_m == 0.F; }));
                if (budget == 32768) {
                    ASSERT_EQ(cut, demand);
                } else {
                    unsigned stopped = 0;
                    for (auto i : cut) {
                        ASSERT_NE(owner[i], ~0U);
                        if (detail[owner[i]]) {
                            EXPECT_EQ(groups[i].error_m, 0.F);
                            continue;
                        }
                        ASSERT_NE(groups[i].parent, ~0U);
                        EXPECT_EQ(owner[groups[i].parent], ~0U);
                        EXPECT_GT(groups[i].error_m, 0.F);
                        ++stopped;
                    }
                    EXPECT_EQ(stopped, 7U);
                }
            }
            auto mesh = std::make_shared<assets::MeshAsset>(*geometry.mesh);
            mesh->indices.clear();
            std::vector<CutRange> expected, actual;
            unsigned              upper = 0;
            for (auto i : cut) {
                auto const& g = groups[i];
                auto const  indices = std::span(geometry.mesh->indices).subspan(g.first_index, g.index_count);
                mesh->indices.insert(mesh->indices.end(), indices.begin(), indices.end());
                if (owner[i] == ~0U) {
                    ++upper;
                    expected.push_back({0, (detail[1] ? cursor[1] : pinned_count[1]) + upper_offset[i], g.index_count});
                } else
                    expected.push_back({owner[i] - 1, detail[owner[i]] ? offset[i] : 0, g.index_count});
            }
            for (auto const& d : viewer.capture_culling_decisions().rows)
                if (d.submitted)
                    actual.push_back({d.source_row, d.first_index, d.index_count});
            auto cpu = world;
            cpu.sections.front().mesh = mesh;
            reference.set_capture_world(cpu, {&control, 1});
            reference.draw(camera, control);
            EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, reference.capture_linear(Output::Depth).pixels);
            ASSERT_NO_FATAL_FAILURE(check_cut_winners(viewer, reference, expected));
            std::ranges::sort(expected);
            std::ranges::sort(actual);
            ASSERT_EQ(actual, expected);
            std::cout << "mixed yaw=" << yaw << " budget=" << budget << " upper=" << upper << " groups=" << cut.size()
                      << " error=" << frame.static_mesh_lod_error_pixels << '\n';
            if (force_refinement) {
                EXPECT_EQ(upper, 0U);
            } else if (yaw == 0) {
                EXPECT_EQ(upper, 2U);
                EXPECT_EQ(upper, cut.size());
            } else {
                ASSERT_EQ(upper, 1U);
                ASSERT_LT(upper, cut.size());
                auto const selected = *std::ranges::find_if(cut, [&](auto i) { return owner[i] == ~0U; });
                if (first_parent == ~0U)
                    first_parent = selected;
                if (yaw > 0)
                    EXPECT_EQ(selected, first_parent);
                else
                    EXPECT_NE(selected, first_parent);
            }
        }
    }
}

TEST(RendererGeometryComparisonGpu, LiveReliefHierarchyCut) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets()), reference(device, test::shader_assets());
    constexpr unsigned w = 512, h = 256;
    viewer.resize(w, h);
    reference.resize(w, h);
    auto  world = scene::geometry_fixture("geo-relief");
    auto& camera = world.camera;
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 16;
    camera.orthographic_height_m = 8;
    auto const  geometry = assets::cook_virtual_geometry(world.sections.front().mesh);
    auto const& groups = geometry.groups;
    auto        frame = geometry_fixture_options(Output::PageResidency);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    viewer.set_interactive_world(world, frame);
    viewer.draw(camera, frame);
    ASSERT_NO_FATAL_FAILURE(settle_pages(viewer, camera, frame));
    // This orthographic fixture exposes every source triangle. Infer the partition
    // from winners, independently of the renderer's page splitter and command offsets.
    auto const            hits = viewer.capture_source_hits();
    auto const            initial = viewer.capture_linear(Output::PageResidency);
    std::vector<unsigned> face_page(world.sections.front().mesh->indices.size() / 3);
    ASSERT_EQ(initial.pixels.size(), hits.size() * 4);
    for (std::size_t i = 0; i < hits.size(); ++i) {
        ASSERT_LT(hits[i].triangle, face_page.size());
        auto& page = face_page[hits[i].triangle];
        auto  id = static_cast<unsigned>(initial.pixels[i * 4 + 1]);
        ASSERT_GE(id, 1U);
        ASSERT_LE(id, 8U);
        ASSERT_TRUE(!page || page == id);
        page = id;
    }
    ASSERT_EQ(std::ranges::count(face_page, 0U), 0);
    std::vector<unsigned> owner(groups.size());
    for (unsigned i = 0; i < groups.size(); ++i) {
        auto const& g = groups[i];
        if (!g.error_m) {
            for (auto face : std::span(geometry.source_triangles).subspan(g.first_index / 3, g.index_count / 3)) {
                auto page = face_page.at(face);
                ASSERT_TRUE(!owner[i] || owner[i] == page);
                owner[i] = page;
            }
        }
        ASSERT_NE(owner[i], 0U);
        if (g.parent != ~0U) {
            auto& parent = owner.at(g.parent);
            parent = !parent || parent == owner[i] ? owner[i] : ~0U;
        }
    }
    // Match the conservative placement bound used for shared GPU draws.
    auto const focal =
        geometry_focal_pixels(camera, w, h) * geometry_transform_scale(DirectX::XMLoadFloat4x4(&world.sections.front().transform));
    // Detail pages concatenate cooked groups in source order.
    std::array<unsigned, 9> cursor{};
    std::vector<unsigned>   offset(groups.size());
    for (unsigned i = 0; i < groups.size(); ++i)
        if (owner[i] != ~0U) {
            offset[i] = cursor[owner[i]];
            cursor[owner[i]] += groups[i].index_count;
        }
    auto const control = geometry_fixture_options(Output::VisibilityRow);
    for (float error : {.5F, .00001F}) {
        for (unsigned budget : {32768U, 256U, 1U, 32768U}) {
            SCOPED_TRACE(error);
            SCOPED_TRACE(budget);
            frame.static_mesh_lod_error_pixels = error;
            frame.mesh_page_budget_kib = budget;
            viewer.draw(camera, frame);
            ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry);
            ASSERT_EQ(viewer.mesh_lods().paging.pages, 8U);
            auto const              image = viewer.capture_linear(Output::PageResidency);
            std::array<unsigned, 9> state{};
            for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
                auto id = static_cast<unsigned>(image.pixels[i + 1]);
                ASSERT_GE(id, 1U);
                ASSERT_LE(id, 8U);
                auto backing = static_cast<unsigned>(image.pixels[i]);
                ASSERT_TRUE(backing == unsigned(scene::PageResidency::Pinned) || backing == unsigned(scene::PageResidency::Detail));
                ASSERT_TRUE(!state[id] || state[id] == backing);
                state[id] = backing;
            }
            ASSERT_EQ(std::ranges::count(state, unsigned(scene::PageResidency::Detail)), viewer.mesh_lods().paging.resident);
            ASSERT_EQ(viewer.mesh_lods().paging.resident, budget == 32768 ? 8U : budget == 256 ? 1U : 0U);
            ASSERT_EQ(std::ranges::count(state, 0U), 1);
            std::vector<unsigned char> resident(groups.size(), 1);
            for (unsigned i = 0; i < groups.size(); ++i) {
                auto const parent = groups[i].parent;
                if (owner[i] != ~0U && parent != ~0U && owner[parent] == owner[i] &&
                    state[owner[i]] == unsigned(scene::PageResidency::Pinned))
                    resident[i] = 0;
            }
            auto const cut = assets::select_geometry_cut(geometry, {0, 0, 0, 1}, focal, error, resident);
            auto       mesh = std::make_shared<assets::MeshAsset>(*geometry.mesh);
            mesh->indices.clear();
            std::array<unsigned, 9> triangles{};
            unsigned                parents = 0;
            for (auto i : cut) {
                ASSERT_NE(owner[i], ~0U);
                auto const& g = groups[i];
                auto        indices = std::span(geometry.mesh->indices).subspan(g.first_index, g.index_count);
                mesh->indices.insert(mesh->indices.end(), indices.begin(), indices.end());
                triangles[owner[i]] += g.index_count / 3;
                parents += g.error_m > 0 && state[owner[i]] == unsigned(scene::PageResidency::Detail);
            }
            auto cpu = world;
            cpu.sections.front().mesh = mesh;
            reference.set_capture_world(cpu, {&control, 1});
            reference.draw(camera, control);
            EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, reference.capture_linear(Output::Depth).pixels);
            std::vector<CutRange> expected_ranges, actual_ranges;
            for (auto i : cut) {
                bool const detail = state[owner[i]] == unsigned(scene::PageResidency::Detail);
                expected_ranges.push_back({owner[i] - 1, detail ? offset[i] : 0, groups[i].index_count});
            }
            ASSERT_NO_FATAL_FAILURE(check_cut_winners(viewer, reference, expected_ranges));
            std::array<unsigned, 9> submitted{};
            for (auto const& d : viewer.capture_culling_decisions().rows) {
                ASSERT_LT(d.source_row, 8U);
                if (!d.submitted)
                    continue;
                submitted[d.source_row + 1] += d.index_count / 3;
                actual_ranges.push_back({d.source_row, d.first_index, d.index_count});
            }
            EXPECT_EQ(submitted, triangles);
            std::ranges::sort(expected_ranges);
            std::ranges::sort(actual_ranges);
            EXPECT_EQ(actual_ranges, expected_ranges);
            if (error == .5F && budget == 32768)
                EXPECT_GT(parents, 0U);
            std::cout << "error=" << error << " budget=" << budget << " groups=" << cut.size() << " detail parents=" << parents
                      << " triangles=" << mesh->indices.size() / 3 << '\n';
        }
    }

    ASSERT_NO_FATAL_FAILURE(check_mixed_cut(viewer, reference, world, frame, geometry, owner, offset, cursor));
    // Force the cut above the page frontier. With all eight page roots
    // available the upper replacement must be identical at either budget.
    ASSERT_GT(std::ranges::count(owner, ~0U), 0);
    frame.static_mesh_lod_error_pixels = 128.F;
    auto const top = assets::select_geometry_cut(geometry, {0, 0, 0, 1}, focal, frame.static_mesh_lod_error_pixels);
    auto       coarse = std::make_shared<assets::MeshAsset>(*geometry.mesh);
    coarse->indices.clear();
    for (auto i : top) {
        ASSERT_EQ(owner[i], ~0U);
        auto const& g = groups[i];
        auto        indices = std::span(geometry.mesh->indices).subspan(g.first_index, g.index_count);
        coarse->indices.insert(coarse->indices.end(), indices.begin(), indices.end());
    }
    auto cpu = world;
    cpu.sections.front().mesh = coarse;
    reference.set_capture_world(cpu, {&control, 1});
    reference.draw(camera, control);
    auto const            expected = reference.capture_linear(Output::Depth);
    std::vector<unsigned> heights(groups.size()), pinned_heights(groups.size());
    for (unsigned i = 0; i < groups.size(); ++i) {
        auto parent = groups[i].parent;
        if (parent == ~0U)
            continue;
        heights[parent] = std::max(heights[parent], heights[i] + 1);
        if (owner[parent] == ~0U)
            pinned_heights[parent] = std::max(pinned_heights[parent], pinned_heights[i] + 1);
    }
    ASSERT_EQ(top.size(), 1U);
    for (unsigned budget : {32768U, 1U, 32768U}) {
        SCOPED_TRACE(budget);
        frame.mesh_page_budget_kib = budget;
        viewer.draw(camera, frame);
        ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry);
        ASSERT_EQ(viewer.mesh_lods().paging.resident, budget == 1 ? 0U : 8U);
        unsigned draws = 0, indices = 0;
        for (auto const& d : viewer.capture_culling_decisions().rows) {
            if (!d.submitted)
                continue;
            EXPECT_EQ(d.source_row, 0U);
            ++draws;
            indices += d.index_count;
        }
        EXPECT_EQ(draws, top.size());
        EXPECT_EQ(indices, coarse->indices.size());
        EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, expected.pixels);
        auto const preview = viewer.capture_linear(Output::ClusterHeight);
        auto const height = (budget == 1 ? pinned_heights : heights)[top.front()];
        ASSERT_GT(height, 0U);
        for (std::size_t i = 2; i < preview.pixels.size(); i += 4)
            ASSERT_EQ(preview.pixels[i], float(height));
        std::cout << "upper cut budget=" << budget << " draws=" << draws << " triangles=" << indices / 3 << '\n';
    }

    // Equal meshes batch by page. Check two independently transformed
    // placements while the camera crosses the boundary between them.
    auto repeat = [](auto& scene) {
        auto copy = scene.sections.front();
        copy.id = 2;
        test::set_translation(copy, {16, 0, 0});
        copy.bounds = test::bounds(copy);
        scene.bounds.max.x = copy.bounds.max.x;
        scene.sections.push_back(copy);
    };
    repeat(world);
    repeat(cpu);
    reference.set_capture_world(cpu, {&control, 1});
    viewer.set_interactive_world(world, frame);
    viewer.draw(camera, frame);
    ASSERT_NO_FATAL_FAILURE(settle_pages(viewer, camera, frame));
    for (float x : {4.F, 8.F, 12.F}) {
        camera.position.x = x;
        for (unsigned budget : {1U, 32768U}) {
            frame.mesh_page_budget_kib = budget;
            viewer.camera_moved();
            reference.camera_moved();
            viewer.draw(camera, frame);
            reference.draw(camera, control);
            ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry);
            EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, reference.capture_linear(Output::Depth).pixels);
            auto const hits = viewer.capture_source_hits();
            ASSERT_EQ(hits.size(), w * h);
            for (unsigned i = 0; i < hits.size(); ++i) {
                ASSERT_EQ(hits[i].entity, i % w < w - unsigned(x * 32) ? 1U : 2U);
                ASSERT_EQ(hits[i].triangle, ~0U);
            }
        }
    }
}

TEST(RendererGeometryComparisonGpu, InteractiveReliefBudgetRecovery) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets()), source(device, test::shader_assets());
    viewer.resize(512, 256);
    source.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto frame = geometry_fixture_options(Output::PageResidency);
    source.set_interactive_world(world, frame);
    source.draw(world.camera, frame);
    auto const exact = source.capture_source_hits();
    auto const depth = source.capture_linear(Output::Depth);
    ASSERT_EQ(exact.size(), 512U * 256U);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 32768;
    viewer.set_interactive_world(world, frame);
    for (unsigned budget : {32768U, 1U, 256U, 32768U}) {
        SCOPED_TRACE(budget);
        bool const transition = frame.mesh_page_budget_kib != budget;
        frame.mesh_page_budget_kib = budget;
        viewer.draw(world.camera, frame);
        ASSERT_NO_FATAL_FAILURE(settle_pages(viewer, world.camera, frame));
        auto const& pages = viewer.mesh_lods().paging;
        ASSERT_TRUE(viewer.frame_plan().effective.gpu_geometry);
        ASSERT_TRUE(viewer.frame_plan().effective.visibility_buffer());
        ASSERT_EQ(pages.pages, 8U);
        ASSERT_LE(pages.resident_bytes, budget * 1024U);
        if (transition)
            ASSERT_TRUE(pages.preparation.page_patch);
        auto const hits = viewer.capture_source_hits();
        auto const backing = viewer.capture_linear(Output::PageResidency);
        auto const actual = viewer.capture_linear(Output::Depth);
        ASSERT_EQ(hits.size(), exact.size());
        ASSERT_EQ(backing.pixels.size(), hits.size() * 4);
        ASSERT_EQ(actual.pixels.size(), depth.pixels.size());
        unsigned pinned = 0;
        float    worst = 0;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            ASSERT_EQ(hits[i].entity, 1U);
            ASSERT_EQ(hits[i].primitive, exact[i].primitive);
            if (backing.pixels[i * 4] == float(scene::PageResidency::Pinned)) {
                ++pinned;
                ASSERT_EQ(hits[i].triangle, ~0U);
            } else {
                ASSERT_EQ(hits[i], exact[i]) << i;
            }
            float delta = std::abs(actual.pixels[i * 4] - depth.pixels[i * 4]);
            ASSERT_TRUE(std::isfinite(delta));
            worst = std::max(worst, delta);
        }
        std::cout << "budget=" << budget << " resident=" << pages.resident << " pinned=" << pinned << " depth=" << worst
                  << " patch=" << pages.preparation.page_patch << '\n';
        // Fixture-specific regression limit for device depth on this fixed projection.
        EXPECT_LE(worst, .00005F);
        if (budget == 32768) {
            EXPECT_EQ(pages.resident, 8U);
            EXPECT_EQ(pinned, 0U);
            EXPECT_EQ(actual.pixels, depth.pixels);
        } else if (budget == 1) {
            EXPECT_EQ(pages.resident, 0U);
            EXPECT_EQ(pinned, hits.size());
        } else {
            EXPECT_EQ(pages.resident, 1U);
            EXPECT_EQ(pinned, 7 * hits.size() / 8);
        }
    }
    // Withdraw a moving view's detail request before it draws, while the
    // previous cut is still referenced by an unfinished submission.
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        viewer.draw(world.camera, frame, FrameExecution::Queued);
        auto const pending = device.last_submission();
        auto       other = world.camera;
        other.position.x = 6;
        auto constrained = frame;
        constrained.mesh_page_budget_kib = 1;
        viewer.camera_moved();
        viewer.prepare(other, constrained);
        EXPECT_EQ(viewer.mesh_lods().paging.resident, 0U);
        EXPECT_TRUE(viewer.mesh_lods().paging.preparation.page_patch);
        constrained.mesh_page_budget_kib = 256;
        viewer.prepare(other, constrained);
        EXPECT_EQ(viewer.mesh_lods().paging.resident, 1U);
        EXPECT_EQ(viewer.mesh_lods().paging.recycled_buffers, 0U);
        viewer.camera_moved();
        viewer.prepare(world.camera, frame);
        EXPECT_TRUE(viewer.mesh_lods().paging.preparation.page_patch);
        EXPECT_EQ(viewer.mesh_lods().paging.resident, 8U);
        EXPECT_FALSE(device.submission_complete(pending));
    });
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.capture_linear(Output::Depth).pixels, depth.pixels);
    EXPECT_EQ(viewer.capture_source_hits(), exact);
}

TEST(RendererGeometryComparisonGpu, CameraPagePressureRecoversExactSourceWhenItFits) {
    using namespace renderer;
    constexpr unsigned pressure_kib = 256, recovery_kib = 1408, funded_kib = 4096;
    constexpr unsigned alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    // The native relief has 129² vertices with a uniform secondary UV and
    // color tail. Its packed VB and full 32-bit IB round independently.
    constexpr auto align = [](unsigned bytes) { return (bytes + alignment - 1) & ~(alignment - 1); };
    constexpr auto source_bytes = align(129U * 129U * 48U + 24U) + align(128U * 128U * 6U * sizeof(unsigned));
    static_assert(source_bytes > pressure_kib * 1024U && source_bytes <= recovery_kib * 1024U);

    graphics::Device device(test::validation());
    auto             shared = std::make_shared<RenderResources>(device);
    auto             isolated = std::make_shared<RenderResources>(device);
    Renderer         source(device, test::shader_assets(), shared);
    Renderer         warm(device, test::shader_assets(), shared);
    Renderer         cold(device, test::shader_assets(), isolated);
    for (auto* view : {&source, &warm, &cold}) {
        view->resize(512, 256);
    }
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16.F;
    world.camera.orthographic_height_m = 8.F;
    auto const& mesh = *world.sections.front().mesh;
    auto        frame = geometry_fixture_options(Output::PageResidency);
    auto const  source_upload = source.set_capture_world(world, {&frame, 1});
    ASSERT_EQ(source_upload.mesh_uploads, 1U);
    source.draw(world.camera, frame);
    GeometryTruth const exact{source.capture_visibility().depth, source.capture_source_hits()};
    ASSERT_EQ(exact.hits.size(), 512U * 256U);
    ASSERT_TRUE(std::ranges::all_of(exact.hits, [](auto const& hit) { return hit.entity == 1U && hit.triangle != ~0U; }));
    {
        auto const raster = shared->find_mesh(mesh);
        ASSERT_TRUE(raster && raster->vertices && raster->indices);
    }
    ASSERT_FALSE(isolated->find_mesh(mesh));

    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = pressure_kib;
    auto const expect_exact = [&](Renderer& view, unsigned growth, unsigned uploads) {
        auto const& plan = view.frame_plan();
        ASSERT_TRUE(plan.available() && plan.effective.visibility_buffer());
        auto const& paging = view.mesh_lods().paging;
        EXPECT_EQ(paging.routing.recovered, 1U);
        EXPECT_EQ(paging.recovery_growth_bytes, growth);
        EXPECT_EQ(paging.unmet_pages, 0U);
        auto const completed = view.latest_completed_frame();
        ASSERT_TRUE(completed && completed->frame_id == view.last_recorded_frame_id());
        EXPECT_EQ(completed->workload.uploads.mesh_uploads, uploads);
        EXPECT_TRUE(view.capture_visibility().depth == exact.depth);
        EXPECT_TRUE(view.capture_source_hits() == exact.hits);
    };

    {
        SCOPED_TRACE("fixed pages reuse raster backing and distinguish ray-only demand");
        auto fixed = frame;
        fixed.gpu_geometry = false;
        RenderResources resources(device);
        MeshLodCache    cache(&resources);
        auto            caster = world;
        caster.sections.front().casts_shadows = true;
        auto const rays = cache.select(caster, world.camera, 512, 256, fixed, {}, 0.F, false, {.rays = true});
        ASSERT_TRUE(rays.choices.front().pages);
        EXPECT_EQ(rays.status.paging.fallback, MeshPageFallback::DetailBudget);
        EXPECT_GT(rays.status.paging.unmet_pages, 0U);
        EXPECT_EQ(rays.status.paging.routing.recovered, 0U);
        EXPECT_EQ(rays.status.paging.routing.paged, 1U);
        EXPECT_FALSE(resources.find_mesh(mesh));
        auto const unlit = cache.select(world, world.camera, 512, 256, fixed, {}, 0.F, false, {.shadow_maps = true});
        EXPECT_TRUE(unlit.choices.front().pages);
        EXPECT_GT(unlit.status.paging.unmet_pages, 0U);
        EXPECT_EQ(unlit.status.paging.routing.recovered, 0U);
        auto& light = caster.lights.emplace_back();
        light.entity = 40;
        light.kind = scene::LightKind::Point;
        light.position = {4, 2, -6};
        light.properties.range = 32;
        light.properties.intensity = 120;
        light.properties.shadows = true;
        auto maps = fixed;
        maps.output = Output::Lighting;
        maps.direct_diffuse = true;
        maps.technique = Technique::Hard;
        Renderer cold_map(device, test::shader_assets());
        cold_map.resize(512, 256);
        EXPECT_EQ(cold_map.set_capture_world(caster, {&maps, 1}).mesh_uploads, 1U);
        cold_map.draw(world.camera, maps);
        ASSERT_TRUE(cold_map.frame_plan().executes(Stage::LocalShadows));
        auto const& paging = cold_map.mesh_lods().paging;
        EXPECT_EQ(paging.fallback, MeshPageFallback::DetailBudget);
        EXPECT_EQ(paging.routing.recovered, 1U);
        EXPECT_EQ(paging.recovery_growth_bytes, 0U);
        EXPECT_EQ(paging.unmet_pages, 0U);
        EXPECT_EQ(paging.resident, 0U);
        EXPECT_GT(paging.over_budget, 0U);
        EXPECT_TRUE(cold_map.capture_source_hits() == exact.hits);
        EXPECT_EQ(warm.set_capture_world(world, {&fixed, 1}).mesh_uploads, 0U);
        warm.draw(world.camera, fixed);
        ASSERT_NO_FATAL_FAILURE(expect_exact(warm, 0U, 0U));
        fixed.recover_mesh_detail = false;
        warm.draw(world.camera, fixed);
        EXPECT_GT(warm.mesh_lods().paging.unmet_pages, 0U);
        EXPECT_NE(warm.capture_visibility().depth, exact.depth);
        fixed.recover_mesh_detail = true;
        warm.draw(world.camera, fixed);
        ASSERT_NO_FATAL_FAILURE(expect_exact(warm, 0U, 0U));
    }

    {
        SCOPED_TRACE("shared placements and independently loaded identical streams");
        RenderResources resources(device);
        MeshLodCache    cache(&resources);
        auto            repeated = world;
        auto            second = world.sections.front();
        second.id = 2;
        repeated.sections.push_back(second);
        auto options = frame;
        options.mesh_page_budget_kib = recovery_kib;
        auto const repeated_cut = cache.select(repeated, world.camera, 512, 256, options);
        EXPECT_EQ(repeated_cut.status.paging.routing.recovered, 2U);
        EXPECT_EQ(repeated_cut.status.paging.recovery_growth_bytes, source_bytes);
        // Equal content can share a page producer, but two distinct raster
        // streams would exceed the available budget.
        repeated.sections.back().mesh = std::make_shared<assets::MeshAsset>(mesh);
        auto const distinct = cache.select(repeated, world.camera, 512, 256, options);
        EXPECT_EQ(distinct.status.paging.routing.recovered, 0U);
        EXPECT_EQ(distinct.status.paging.recovery_growth_bytes, 0U);
        EXPECT_GT(distinct.status.paging.unmet_pages, 0U);
        ASSERT_TRUE(distinct.choices.front().pages);
        EXPECT_EQ(distinct.choices.front().pages, distinct.choices.back().pages);
    }
    {
        SCOPED_TRACE("cold pressure");
        // Synchronous cooking prevents a temporary authored draw from
        // filling the isolated mesh cache before the pressure decision.
        cold.set_capture_world(world, {&frame, 1});
        cold.draw(world.camera, frame);
        ASSERT_TRUE(cold.frame_plan().effective.gpu_geometry);
        auto const& paging = cold.mesh_lods().paging;
        EXPECT_EQ(paging.routing.recovered, 0U);
        EXPECT_EQ(paging.recovery_growth_bytes, 0U);
        EXPECT_GT(paging.unmet_pages, 0U);
        EXPECT_FALSE(isolated->find_mesh(mesh));
        auto const hits = cold.capture_source_hits();
        ASSERT_EQ(hits.size(), exact.hits.size());
        EXPECT_TRUE(std::ranges::all_of(hits, [](auto const& hit) { return hit.entity == 1U; }));
        EXPECT_TRUE(std::ranges::any_of(hits, [](auto const& hit) { return hit.triangle == ~0U; }));
        EXPECT_TRUE(cold.capture_visibility().depth != exact.depth);
    }
    {
        SCOPED_TRACE("retained raster source");
        EXPECT_EQ(warm.set_capture_world(world, {&frame, 1}).mesh_uploads, 0U);
        warm.draw(world.camera, frame);
        ASSERT_NO_FATAL_FAILURE(expect_exact(warm, 0U, 0U));
        EXPECT_TRUE(source.capture_source_hits() == exact.hits);
        // A policy change alone must invalidate the selection window.
        auto pages_only = frame;
        pages_only.recover_mesh_detail = false;
        warm.draw(world.camera, pages_only);
        EXPECT_GT(warm.mesh_lods().paging.unmet_pages, 0U);
        EXPECT_NE(warm.capture_visibility().depth, exact.depth);
        warm.draw(world.camera, frame);
        ASSERT_NO_FATAL_FAILURE(expect_exact(warm, 0U, 0U));
    }
    {
        SCOPED_TRACE("budget fits but device growth is denied");
        auto const limit = device.optional_growth_limit();
        device.set_optional_growth_limit(0);
        auto denied = frame;
        denied.mesh_page_budget_kib = recovery_kib - 1;
        cold.draw(world.camera, denied);
        device.set_optional_growth_limit(limit);
        auto const& paging = cold.mesh_lods().paging;
        EXPECT_EQ(paging.routing.recovered, 0U);
        EXPECT_EQ(paging.recovery_growth_bytes, 0U);
        EXPECT_GT(paging.unmet_pages, 0U);
        EXPECT_FALSE(isolated->find_mesh(mesh));
        EXPECT_TRUE(cold.capture_visibility().depth != exact.depth);
    }
    {
        SCOPED_TRACE("new exact source fits the budget");
        frame.mesh_page_budget_kib = recovery_kib;
        cold.draw(world.camera, frame);
        ASSERT_NO_FATAL_FAILURE(expect_exact(cold, source_bytes, 1U));
    }
    {
        SCOPED_TRACE("funded GPU paging resumes");
        frame.mesh_page_budget_kib = funded_kib;
        cold.draw(world.camera, frame);
        ASSERT_TRUE(cold.frame_plan().effective.gpu_geometry);
        auto const& paging = cold.mesh_lods().paging;
        EXPECT_EQ(paging.routing.recovered, 0U);
        EXPECT_EQ(paging.recovery_growth_bytes, 0U);
        EXPECT_EQ(paging.unmet_pages, 0U);
        EXPECT_EQ(paging.resident, 8U);
        EXPECT_TRUE(cold.capture_visibility().depth == exact.depth);
        EXPECT_TRUE(cold.capture_source_hits() == exact.hits);
        EXPECT_TRUE(std::ranges::any_of(cold.capture_geometry_trace().rows, [](auto const& row) {
            return row.residency == scene::PageResidency::Detail && row.winning_pixels > 0U;
        }));
    }
}

TEST(RendererGeometryComparisonGpu, StreamedHierarchyViewport) {
    graphics::Device   device(test::validation());
    renderer::Renderer gpu(device, test::shader_assets()), reference(device, test::shader_assets());
    gpu.resize(width, height);
    reference.resize(width, height);
    auto world = textured_grid();
    world.camera.position.z = -24.F;
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::Off;
    frame.ambient_occlusion = false;
    frame.capture_guides = true;
    frame.capture_occlusion_counts = true;
    frame.gpu_frustum_culling = true;
    reference.set_interactive_world(world, frame);
    reference.draw(world.camera, frame);
    frame.gpu_geometry = frame.mesh_cluster_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 16384;
    gpu.set_interactive_world(world, frame);
    gpu.draw(world.camera, frame);
    ASSERT_TRUE(gpu.frame_plan().effective.gpu_geometry);
    settle_pages(gpu, world.camera, frame);
    ASSERT_GT(gpu.mesh_lods().paging.resident, 1U);
    ASSERT_TRUE(gpu.mesh_lods().paging.fully_resident);
    EXPECT_EQ(gpu.mesh_lods().paging.resident, gpu.mesh_lods().paging.pages);
    auto const counts = gpu.capture_culling_counts();
    ASSERT_GT(counts.size(), 512U);
    EXPECT_EQ(std::ranges::count(counts, 1U), 512);
    EXPECT_EQ(gpu.capture_surface_ids().pixels, reference.capture_surface_ids().pixels);
    EXPECT_EQ(relative_rgb_error(gpu.capture_linear(), reference.capture_linear()), 0.);
    auto moved = world.camera;
    moved.position.x += 8.F;
    moved.yaw += .2F;
    gpu.draw(moved, frame);
    auto control = frame;
    control.gpu_geometry = control.mesh_cluster_culling = false;
    control.static_mesh_lod_error_pixels = 0;
    control.mesh_page_budget_kib = 0;
    reference.draw(moved, control);
    EXPECT_TRUE(gpu.mesh_lods().paging.fully_resident);
    EXPECT_EQ(gpu.mesh_lods().paging.uploads, 0U);
    EXPECT_EQ(gpu.mesh_lods().paging.visibility.header_bytes, 0U);
    EXPECT_EQ(gpu.capture_surface_ids().pixels, reference.capture_surface_ids().pixels);
    frame.mesh_page_budget_kib = 1;
    gpu.draw(world.camera, frame);
    reference.draw(world.camera, control);
    EXPECT_FALSE(gpu.mesh_lods().paging.fully_resident);
    EXPECT_EQ(gpu.mesh_lods().paging.resident, 0U);
    EXPECT_EQ(gpu.capture_surface_ids().pixels, reference.capture_surface_ids().pixels);
    frame.output = renderer::Output::PathReference;
    EXPECT_FALSE(renderer::resolve_work_limits(frame).gpu_geometry);
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, CameraPagePatchMatchesFreshPublication) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets()), fresh(device, test::shader_assets());
    viewer.resize(width, height);
    fresh.resize(width, height);
    auto world = textured_grid();
    world.camera.position.z = -24.F;
    world.bounds = world.sections.front().bounds;
    world.lights.front().properties.shadows = true;
    for (bool casts : {false, true}) {
        world.sections.front().casts_shadows = casts;
        if (casts) {
            auto copy = world.sections.front();
            copy.id = 42;
            test::set_translation(copy, {4, 0, -1});
            copy.bounds = test::bounds(copy);
            world.bounds.max.x = copy.bounds.max.x;
            world.bounds.min.z = copy.bounds.min.z;
            world.sections.push_back(std::move(copy));
        }
        FrameOptions frame;
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
        frame.technique = Technique::Off;
        frame.capture_guides = true;
        frame.static_mesh_lod_error_pixels = .001F;
        frame.mesh_page_budget_kib = 1;
        viewer.set_capture_world(world, std::span(&frame, 1));
        viewer.draw(world.camera, frame);
        for (unsigned budget : {16384U, 1U, 16384U}) {
            auto const revision = viewer.world_revision();
            frame.mesh_page_budget_kib = budget;
            viewer.draw(world.camera, frame);
            ASSERT_TRUE(viewer.mesh_lods().paging.preparation.page_patch);
            EXPECT_EQ(viewer.mesh_lods().paging.preparation.assemble_ms, 0.);
            EXPECT_GT(viewer.world_revision().revision, revision.revision);
            auto const casters = viewer.world_changes().since(revision, scene::ChangeConsumer::ShadowCasters);
            // Authored permission survives. A camera page is never a
            // substitute for a mapped caster, even while maps are off.
            EXPECT_FALSE(casters.full || casters.count);
            ASSERT_TRUE(viewer.mesh_lods().demand);
            EXPECT_FALSE(viewer.mesh_lods().demand->shadows.active());
            fresh.set_capture_world(world, std::span(&frame, 1));
            fresh.draw(world.camera, frame);
            EXPECT_EQ(viewer.capture_surface_ids().pixels, fresh.capture_surface_ids().pixels);
            EXPECT_EQ(viewer.capture_linear().pixels, fresh.capture_linear().pixels);
        }
        viewer.draw(world.camera, frame);
        EXPECT_FALSE(viewer.mesh_lods().paging.preparation.page_patch);
        auto const before_maps = viewer.world_revision();
        frame.capture_occlusion_counts = true;
        frame.technique = Technique::Hard;
        viewer.draw(world.camera, frame);
        ASSERT_TRUE(viewer.mesh_lods().demand);
        EXPECT_TRUE(viewer.mesh_lods().demand->shadows.active());
        auto const activation = viewer.world_changes().since(before_maps, scene::ChangeConsumer::ShadowCasters);
        EXPECT_EQ(activation.full || activation.count, casts);
        auto const trace = viewer.capture_geometry_trace();
        EXPECT_EQ(std::ranges::count_if(trace.rows, [](auto const& row) { return row.logical.readers.caster; }),
                  casts ? world.sections.size() : 0U);
        for (auto const& row : trace.rows)
            if (row.logical.readers.caster) {
                EXPECT_FALSE(row.logical.readers.camera);
                EXPECT_EQ(row.key.page, 0U);
            }
        fresh.set_capture_world(world, std::span(&frame, 1));
        fresh.draw(world.camera, frame);
        EXPECT_EQ(viewer.capture_linear().pixels, fresh.capture_linear().pixels);
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, GeometryPreviewChannels) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned size = 65;
    constexpr auto     center = 4U * (size * (size / 2) + size / 2);
    view.resize(size, size);
    auto world = scene::geometry_fixture("geo-cube");
    world.sections.front().id = 42;
    auto const z = world.sections.front().bounds.min.z;
    for (bool software : {false, true}) {
        SCOPED_TRACE(software);
        auto frame = geometry_fixture_options(Output::LinearDepth);
        frame.primary_visibility = software ? scene::PrimaryVisibility::SoftwareRay : scene::PrimaryVisibility::Raster;
        view.set_capture_world(world, {&frame, 1});
        frame.output = Output::SurfaceId;
        view.draw(world.camera, frame);
        auto const ids = view.capture_linear(Output::SurfaceId);
        auto const integer_ids = view.capture_surface_ids();
        ASSERT_EQ(integer_ids.pixels.size(), size * size);
        ASSERT_EQ(integer_ids.pixels[center / 4], 42U);
        for (std::size_t i = 0; i < integer_ids.pixels.size(); ++i) {
            ASSERT_EQ(ids.pixels[i * 4], float(integer_ids.pixels[i]));
            ASSERT_EQ(ids.pixels[i * 4 + 3], integer_ids.pixels[i] ? 1.F : 0.F);
            if (software && integer_ids.pixels[i]) {
                ASSERT_EQ(ids.pixels[i * 4 + 1], -1.F);
                ASSERT_EQ(ids.pixels[i * 4 + 2], -1.F);
            }
        }
        ASSERT_EQ(integer_ids.pixels.front(), 0U);
        for (auto channel : {Output::Depth, Output::LinearDepth, Output::WorldPosition, Output::GeometricNormal, Output::MaterialId,
                             Output::RayHitDistance, Output::TraceType}) {
            SCOPED_TRACE(static_cast<int>(channel));
            frame.output = channel;
            view.draw(world.camera, frame);
            ASSERT_EQ(view.frame_plan().effective.primary_visibility, frame.primary_visibility);
            auto const image = view.capture_linear(channel);
            ASSERT_EQ(image.pixels.size(), 4U * size * size);
            auto const* sample = image.pixels.data() + center;
            EXPECT_EQ(sample[3], 1.F);
            auto const preview = view.capture();
            ASSERT_EQ(preview.size(), image.pixels.size());
            for (std::size_t pixel = 0; pixel < integer_ids.pixels.size(); ++pixel) {
                auto const i = pixel * 4U;
                bool const hit = integer_ids.pixels[pixel] != 0;
                ASSERT_EQ(image.pixels[i + 3], (hit || channel == Output::Depth) ? 1.F : 0.F) << pixel;
                if (!hit) {
                    for (unsigned c = 0; c < 3; ++c) {
                        ASSERT_EQ(image.pixels[i + c], channel == Output::Depth ? 1.F : 0.F) << pixel;
                        ASSERT_EQ(preview[i + c], 0U) << pixel;
                    }
                }
            }
            if (trace_output(channel)) {
                float const far_plane = world.camera.far_distance_m > 0 ? world.camera.far_distance_m : 1000.F;
                auto const  tint = software ? std::array{1.F, .4F, .1F} : std::array{.1F, .8F, 1.F};
                for (std::size_t i = 0; i < preview.size(); i += 4) {
                    float const shade = std::clamp(1.F - std::log2(1.F + image.pixels[i]) / std::log2(1.F + far_plane), 0.F, 1.F);
                    for (unsigned c = 0; c < 3; c++) {
                        float const value = channel == Output::TraceType ? tint[c] : shade;
                        ASSERT_NEAR(float(preview[i + c]), image.pixels[i + 3] * value * 255.F, 1.F) << i / 4;
                    }
                }
                device.begin();
                view.record_preview_overlay(nullptr);
                device.submit(false);
                EXPECT_EQ(view.capture(), preview);
            }
            if (channel == Output::Depth)
                EXPECT_LT(sample[0], 1.F);
            else if (channel == Output::TraceType)
                EXPECT_EQ(sample[0], software ? 3.F : 2.F);
            else if (channel == Output::RayHitDistance)
                EXPECT_NEAR(sample[0], z - world.camera.position.z, .001F);
            else if (channel == Output::LinearDepth)
                EXPECT_NEAR(sample[0], z - world.camera.position.z, .0001F);
            else if (channel == Output::MaterialId) {
                EXPECT_EQ(sample[0], 1.F);
                EXPECT_EQ(image.pixels.front(), 0.F);
            } else {
                EXPECT_NEAR(sample[0], 0.F, .0001F);
                EXPECT_NEAR(sample[1], 0.F, .0001F);
                EXPECT_NEAR(sample[2], channel == Output::WorldPosition ? z : -1.F, .0001F);
            }
        }
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, DynamicMarkerRetainsStaticPages) {
    using namespace renderer;
    graphics::Device device(test::validation());
    for (auto output : {Output::BaseColor, Output::MotionVectors}) {
        SCOPED_TRACE(static_cast<int>(output));
        Renderer viewer(device, test::shader_assets()), fresh(device, test::shader_assets());
        viewer.resize(256, 128);
        fresh.resize(256, 128);
        auto world = scene::geometry_fixture("geo-relief");
        world.camera.projection_kind = scene::CameraProjection::Orthographic;
        world.camera.orthographic_width_m = 16;
        world.camera.orthographic_height_m = 8;
        auto& marker = world.sections.emplace_back(test::section(2));
        marker.casts_shadows = false;
        test::set_translation(marker, {0, 0, -1});
        marker.bounds = test::bounds(marker);
        world.bounds.min.z = marker.bounds.min.z;
        world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{1}});
        auto frame = geometry_fixture_options(output);
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
        frame.static_mesh_lod_error_pixels = .00001F;
        frame.mesh_page_budget_kib = 32768;
        viewer.set_interactive_world(world, frame);
        viewer.draw(world.camera, frame);
        ASSERT_NO_FATAL_FAILURE(settle_pages(viewer, world.camera, frame));
        ASSERT_TRUE(viewer.mesh_lods().paging.fully_resident);
        ASSERT_NE(viewer.geometry_rows(), nullptr);
        ASSERT_EQ(viewer.geometry_rows()->rows(0).size(), 8U);
        ASSERT_EQ(viewer.geometry_rows()->rows(1).front(), 8U);
        for (unsigned pose = 0; pose < 5; ++pose) {
            SCOPED_TRACE(pose);
            test::set_translation(marker, {float(pose) - 2.F, 0, -1});
            marker.bounds = test::bounds(marker);
            marker.material.base_color = {float(pose) * .25F, 1.F, 0};
            if (pose == 3)
                frame.static_mesh_lod_error_pixels = .00002F;
            if (pose == 2) {
                auto skipped = world;
                test::set_translation(skipped.sections.back(), {3.F, 0, -1});
                skipped.sections.back().bounds = test::bounds(skipped.sections.back());
                viewer.set_interactive_world(std::move(skipped), frame);
            }
            auto const stats = viewer.set_interactive_world(world, frame);
            EXPECT_EQ(viewer.mesh_lods().pose_reused, pose != 3);
            EXPECT_EQ(stats.mesh_uploads, 0U);
            viewer.draw(world.camera, frame);
            auto control = world;
            control.animation_layout.reset();
            fresh.set_capture_world(std::move(control), {&frame, 1});
            fresh.draw(world.camera, frame);
            auto hits = viewer.capture_source_hits();
            ASSERT_GT(std::ranges::count_if(hits, [](auto const& hit) { return hit.entity == 2; }), 0);
            EXPECT_EQ(hits, fresh.capture_source_hits());
            if (output == Output::BaseColor)
                EXPECT_EQ(viewer.capture_linear(Output::BaseColor).pixels, fresh.capture_linear(Output::BaseColor).pixels);
            else if (pose > 0) {
                auto const motion = viewer.capture_linear(frame.output);
                EXPECT_EQ(motion.pixels, fresh.capture_linear(frame.output).pixels);
                auto const index = std::ranges::find_if(hits, [](auto const& hit) { return hit.entity == 2; }) - hits.begin();
                EXPECT_GT(motion.pixels[4 * index + 3], .5F);
                // Motion is previous minus current UV for a one-metre translation.
                EXPECT_NEAR(motion.pixels[4 * index], -1.F / world.camera.orthographic_width_m, .00001F);
            }
        }
        device.wait_idle();
    }
}

TEST(RendererGeometryComparisonGpu, PagePatchPreservesUnchangedMotionHistory) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(512, 256);
    auto world = scene::geometry_fixture("geo-relief");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 16;
    world.camera.orthographic_height_m = 8;
    auto& marker = world.sections.emplace_back(test::section(2));
    test::set_translation(marker, {0, 0, -1});
    marker.casts_shadows = false;
    marker.bounds = test::bounds(marker);
    world.bounds.min.z = marker.bounds.min.z;
    auto frame = geometry_fixture_options(Output::MotionVectors);
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.mesh_page_budget_kib = 1;
    viewer.set_capture_world(world, {&frame, 1});
    auto check = [&](bool marker_valid, bool pages_valid) {
        viewer.draw(world.camera, frame);
        auto const ids = viewer.capture_linear(Output::SurfaceId);
        auto const motion = viewer.capture_linear(Output::MotionVectors);
        ASSERT_EQ(ids.pixels.size(), motion.pixels.size());
        unsigned markers = 0, relief = 0;
        for (std::size_t i = 0; i < ids.pixels.size(); i += 4) {
            bool const is_marker = ids.pixels[i] == 2.F;
            if (is_marker)
                ++markers;
            else {
                ASSERT_EQ(ids.pixels[i], 1.F);
                ++relief;
            }
            ASSERT_EQ(motion.pixels[i + 3] > .5F, is_marker ? marker_valid : pages_valid);
        }
        EXPECT_GT(markers, 0U);
        EXPECT_GT(relief, 0U);
    };
    auto change = [&](unsigned budget) {
        frame.mesh_page_budget_kib = budget;
        viewer.prepare(world.camera, frame);
        ASSERT_TRUE(viewer.mesh_lods().paging.preparation.page_patch);
    };
    check(false, false);
    check(true, true);
    change(32768);
    check(true, false);
    check(true, true);
    // Two changes before a completed frame cannot restore stale history.
    change(1);
    change(32768);
    check(true, false);
    check(true, true);
    change(1);
    viewer.reset_surface_history();
    check(false, false);
    check(true, true);
    // A replacement world invalidates any queued row indices.
    change(32768);
    auto cube = scene::geometry_fixture("geo-cube");
    viewer.set_capture_world(cube, {&frame, 1});
    viewer.draw(cube.camera, frame);
    viewer.draw(cube.camera, frame);
    auto const steady = viewer.capture_linear(Output::MotionVectors);
    EXPECT_GT(steady.pixels[(128U * 512U + 256U) * 4U + 3U], .5F);
}

TEST(RendererGeometryComparisonGpu, AnimatedResidentRaySource) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewport(device, test::shader_assets());
    viewport.resize(80, 48);
    auto world = textured_grid();
    world.sections.front().primitive = 17;
    world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{0}});
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::RayTraced;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 32768;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    viewport.set_capture_world(world, {&frame, 1});
    viewport.draw(world.camera, frame);
    viewport.set_interactive_world(world, frame);
    viewport.draw(world.camera, frame);
    settle_pages(viewport, world.camera, frame);
    ASSERT_TRUE(viewport.mesh_lods().paging.fully_resident);
    auto const* layout = viewport.geometry_rows();
    ASSERT_NE(layout, nullptr);
    ASSERT_EQ(layout->rows(0).size(), viewport.mesh_lods().paging.pages + 1U);
    float previous = 0.F;
    for (float x : {16.F, -16.F, 0.F}) {
        SCOPED_TRACE(x);
        auto& row = world.sections.front();
        test::set_translation(row, {x, 0, 0});
        world.bounds = row.bounds = test::bounds(row);
        device.wait_idle();
        SceneUploadStats stats;
        test::run_with_gpu_held(device, [&] {
            viewport.draw(world.camera, frame, FrameExecution::Queued);
            auto const prior = device.last_submission();
            stats = viewport.set_interactive_world(world, frame);
            EXPECT_FALSE(device.submission_complete(prior));
        });
        EXPECT_TRUE(viewport.mesh_lods().pose_reused);
        EXPECT_EQ(layout, viewport.geometry_rows());
        EXPECT_EQ(stats.mesh_uploads, 0U);
        viewport.draw(world.camera, frame);
        ASSERT_TRUE(viewport.frame_plan().effective.gpu_geometry);
        auto const completed = viewport.latest_completed_frame();
        ASSERT_TRUE(completed);
        EXPECT_EQ(completed->geometry_updates.repacks, 0U);
        EXPECT_EQ(completed->geometry_updates.upload_bytes, 0U);
        auto const layouts = viewport.ray_mesh_layouts();
        ASSERT_EQ(layouts.size(), 1U);
        EXPECT_EQ(layouts.front().placements, 1U);
        EXPECT_EQ(layouts.front().triangles, 128U * 128U * 2U);
        auto segment = [&](float offset) { return viewport.trace_shadow_segment({offset + .04F, .03F, -1.F}, {offset + .04F, .03F, 1.F}); };
        auto const hit = segment(x);
        ASSERT_EQ(hit.status, ShadowSegmentStatus::Blocked);
        EXPECT_EQ(hit.primitive, 17U);
        EXPECT_EQ(hit.source_triangle, 2U * (64 * 128 + 64));
        EXPECT_EQ(segment(previous).status, ShadowSegmentStatus::Clear);
        previous = x;
    }
    device.wait_idle();
}

// Consumer fixture v1. The second sheet lies outside both camera frusta,
// inside the fixed point light and on the positive bounded query.
scene::RenderWorldSnapshot relief_readers() {
    auto  world = scene::geometry_fixture("geo-relief");
    auto& first = world.sections.front();
    first.casts_shadows = true;
    first.primitive = 17;
    auto second = first;
    second.id = 2;
    second.transform._41 = 20;
    second.bounds.min.x += 20;
    second.bounds.max.x += 20;
    world.bounds.max.x = second.bounds.max.x;
    world.sections.push_back(second);
    auto& light = world.lights.emplace_back();
    light.entity = 40;
    light.kind = scene::LightKind::Point;
    light.position = {4, 2, -6};
    light.properties.range = 32;
    light.properties.intensity = 120;
    light.properties.shadows = true;
    return world;
}

TEST(RendererGeometryComparisonGpu, CameraPackingPreservesRayInputs) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(65, 49);
    auto world = relief_readers();
    auto target = world.sections[0], blocker = world.sections[1];
    target.casts_shadows = false;
    blocker.material.double_sided = true;
    test::set_translation(blocker, {10, 0, -5});
    blocker.bounds = test::bounds(blocker);
    world.lights.front().position = {20, 0, -10};
    world.bounds = {{-18, -4, -6}, {30, 4, 1}};
    target.material.base_color_texture.image = test::texel({235, 245, 255, 255});
    blocker.material.base_color_texture.image = test::texel({255, 235, 245, 255});
    auto left = target;
    left.id = 3;
    left.readers = {true, false, false};
    left.material.roughness = .33F;
    test::set_translation(left, {-8.6F, 0, -.5F});
    left.bounds = test::bounds(left);
    auto right = left;
    right.id = 4;
    right.material.base_color_texture = blocker.material.base_color_texture;
    right.material.roughness = .66F;
    test::set_translation(right, {8.6F, 0, -.5F});
    right.bounds = test::bounds(right);
    FrameOptions frame;
    frame.technique = Technique::RayTraced;
    frame.ray_build.asynchronous = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.ambient_occlusion = false;
    frame.capture_guides = true;
    frame.shadow_receiver = ShadowReceiverRequest{32, 24, 1};
    constexpr unsigned triangle = 2 * (64 * 128 + 64);
    auto const&        mesh = *blocker.mesh;
    auto               z = [&](unsigned corner) { return mesh.vertices.at(mesh.indices.at(triangle * 3 + corner)).position.z; };
    // At local (1/32,1/64), the cell weights are (1/2,1/4,1/4).
    double const expected = 1. + .5 * z(0) + .25 * (z(1) + double(z(2)));
    auto const   draw = [&](bool moved = false) {
        view.draw(world.camera, frame);
        ASSERT_TRUE(view.frame_plan().available());
        ASSERT_EQ(view.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
        auto const              pub = view.geometry_publication();
        DirectX::XMFLOAT3 const start{10.03125F, .015625F, -6.F}, end{start.x, start.y, -4.95F};
        auto const              short_ray = view.trace_shadow_segment(start, {start.x, start.y, -5.05F}, pub);
        auto const              long_ray = view.trace_shadow_segment(start, end, pub);
        auto const              hit = view.project_source(pub, blocker.surface_key(), start, end);
        EXPECT_EQ(short_ray.status, ShadowSegmentStatus::Clear);
        EXPECT_EQ(long_ray.status, moved ? ShadowSegmentStatus::Clear : ShadowSegmentStatus::Blocked);
        EXPECT_EQ(hit.status, moved ? ProjectionStatus::Miss : ProjectionStatus::Unique);
        if (!moved) {
            EXPECT_EQ(long_ray.entity, 2U);
            EXPECT_EQ(long_ray.primitive, 17U);
            EXPECT_EQ(long_ray.source_triangle, triangle);
            EXPECT_EQ(hit.source_triangle, triangle);
            EXPECT_NEAR(hit.position_m.z - start.z, expected, 1.e-5);
        }
        auto const receiver = view.shadow_receiver(*frame.shadow_receiver);
        ASSERT_TRUE(receiver && receiver->receiver);
        EXPECT_EQ(receiver->receiver->entity, target.id);
        EXPECT_EQ(receiver->source, ReceiverSource::Ray);
        EXPECT_EQ(receiver->ray_result, moved ? ReceiverOcclusion::Clear : ReceiverOcclusion::Blocked);
        EXPECT_EQ(receiver->caster.has_value(), !moved);
        if (receiver->caster)
            EXPECT_EQ(receiver->caster->entity, 2U);
        EXPECT_EQ(receiver->sample.visibility, moved ? 1.F : 0.F);
        EXPECT_EQ(view.capture_source_hits().at(24 * 65 + 32).entity, target.id);
    };
    auto const unchanged = [](SceneUploadStats const& stats, bool shifted) {
        EXPECT_FALSE(stats.ray_tlas_rebuilt || stats.ray_tlas_refitted || stats.ray_blas_uploaded);
        EXPECT_EQ(stats.ray_blas_builds + stats.ray_blas_refits, 0U);
        EXPECT_EQ(stats.ray_tlas_upload_bytes + stats.ray_instance_upload_bytes, 0U);
        EXPECT_EQ(stats.ray_surface_row_upload_bytes, shifted ? 2 * sizeof(unsigned) : 0U);
        EXPECT_EQ(stats.material_bindings_generated, 0U);
    };
    auto const publish = [&] { return view.set_capture_world(world, {&frame, 1}); };
    world.sections = {target, blocker, left, right};
    auto const initial = publish();
    ASSERT_TRUE(initial.ray_tlas_rebuilt);
    ASSERT_EQ(initial.material_bindings_generated, 2U);
    ASSERT_NO_FATAL_FAILURE(draw());
    auto const earlier = view.geometry_publication();
    // Hold a real draw through replacement. Only the ray-to-surface map
    // should retire in the RayTracing pool. The shared rows change too.
    auto const pending = [&] {
        return device.gpu_memory_snapshot().subsystem(graphics::MemorySubsystem::RayTracing).pending_retirement_bytes;
    };
    device.wait_idle();
    test::run_with_gpu_held(device, [&] {
        device.begin();
        view.record(world.camera, frame);
        device.submit(false);
        auto const fence = device.last_submission();
        auto const before = pending();
        world.sections = {right, target, left, blocker};
        unchanged(publish(), true);
        EXPECT_FALSE(device.submission_complete(fence));
        EXPECT_GT(pending(), before);
    });
    device.wait_idle();
    EXPECT_EQ(pending(), 0U);
    EXPECT_THROW(static_cast<void>(view.capture_source_hits()), std::logic_error);
    EXPECT_EQ(view.trace_shadow_segment({0, 0, -6}, {0, 0, 1}, earlier).status, ShadowSegmentStatus::Stale);
    ASSERT_NO_FATAL_FAILURE(draw());
    std::swap(world.sections[0], world.sections[2]);
    unchanged(publish(), false);
    ASSERT_NO_FATAL_FAILURE(draw());
    world.sections = {target, blocker};
    unchanged(publish(), true);
    ASSERT_NO_FATAL_FAILURE(draw());
    test::set_translation(world.sections.back(), {21, 0, -5});
    world.sections.back().bounds = test::bounds(world.sections.back());
    EXPECT_TRUE(publish().ray_tlas_refitted);
    ASSERT_NO_FATAL_FAILURE(draw(true));
    world.sections.back() = blocker;
    EXPECT_TRUE(publish().ray_tlas_refitted);
    ASSERT_NO_FATAL_FAILURE(draw());
}

TEST(RendererGeometryRecords, IndependentReadersPreserveAuthoredCasterPermission) {
    using namespace renderer;
    auto source = test::section(1);
    auto page = source;
    page.mesh_page = 1;
    source.readers = {.camera = false, .caster = false, .rays = true};
    page.readers = {.camera = true, .caster = true, .rays = false};
    auto records = GeometryRecords{}.stage(std::array{source, page});
    ASSERT_EQ(records.rows().size(), 2U);
    EXPECT_EQ(records.rows()[0].section, records.rows()[1].section);
    EXPECT_TRUE(source.casts_shadows);
    EXPECT_EQ(records.rows()[0].readers, (GeometryReaders{false, false, true}));
    EXPECT_EQ(records.rows()[1].readers, (GeometryReaders{true, true, false}));
    page.casts_shadows = false;
    auto next = records.stage(std::array{source, page});
    EXPECT_EQ(next.rows()[1].section, records.rows()[1].section);
    EXPECT_EQ(next.rows()[1].readers, (GeometryReaders{true, false, false}));
}

TEST(RendererGeometryRecords, PlacementSurvivesPageExpansionAndReordering) {
    using namespace renderer;
    auto world = relief_readers();
    auto other_section = world.sections[0];
    ++other_section.primitive;
    world.sections.push_back(other_section);
    auto foliage = other_section;
    foliage.foliage_owner = 19;
    world.sections.push_back(foliage);
    auto       records = GeometryRecords{}.stage(world.sections);
    auto const initial = records.rows();
    ASSERT_EQ(initial.size(), 4U);
    EXPECT_EQ(initial[0].placement, initial[2].placement);
    EXPECT_NE(initial[0].section, initial[2].section);
    EXPECT_NE(initial[2].placement, initial[3].placement);
    EXPECT_NE(initial[0].placement, initial[1].placement);
    auto page = world.sections[0];
    page.readers = {.camera = true, .caster = false, .rays = false};
    page.mesh_page = 1;
    world.sections[0].readers.camera = false;
    world.sections.push_back(page);
    ++page.mesh_page;
    world.sections.push_back(page);
    std::ranges::reverse(world.sections);
    auto expanded = records.stage(world.sections);
    ASSERT_EQ(expanded.rows().size(), 6U);
    // Rows from a different primitive or foliage owner are not this
    // receiver's source, even when the mesh and entity are shared.
    ASSERT_TRUE(std::ranges::equal(expanded.ray_rows(), std::array{2U, 3U, 4U, 5U}));
    EXPECT_EQ(expanded.rows()[0].ray_source, 3U);
    EXPECT_EQ(expanded.rows()[1].ray_source, 3U);
    auto ambiguous = world.sections;
    ambiguous.push_back(world.sections.back());
    EXPECT_EQ(expanded.stage(ambiguous).rows()[0].ray_source, ~0U);
    ambiguous.pop_back();
    ambiguous.back().readers.rays = false;
    EXPECT_EQ(expanded.stage(ambiguous).rows()[0].ray_source, ~0U);
    std::ranges::rotate(ambiguous, ambiguous.end() - 1);
    ambiguous.front().readers.rays = true;
    EXPECT_EQ(expanded.stage(ambiguous).rows()[1].ray_source, 0U);
    for (auto i : {0U, 1U, 5U}) {
        EXPECT_EQ(expanded.rows()[i].placement, initial[0].placement);
        EXPECT_EQ(expanded.rows()[i].section, initial[0].section);
    }
    for (std::size_t i = 0; i < world.sections.size(); ++i) {
        auto const& old = world.sections[i];
        auto const  membership = expanded.rows()[i].readers;
        EXPECT_EQ(membership.camera, old.readers.camera);
        EXPECT_EQ(membership.caster, old.map_caster());
        EXPECT_EQ(membership.rays, old.readers.rays);
    }
    auto removed = expanded.stage({});
    auto recreated = removed.stage(world.sections);
    EXPECT_NE(recreated.rows()[0].placement, initial[0].placement);
    EXPECT_NE(recreated.rows()[0].section, initial[0].section);
}

TEST(RendererGeometryComparisonGpu, ReliefDerivedResidency) {
    using namespace renderer;
    using Group = graphics::MemorySubsystem;
    graphics::Device device(test::validation());
    auto const       world = relief_readers();
    auto const&      source = *world.sections.front().mesh;
    ASSERT_EQ(&source, world.sections.back().mesh.get());
    // Fresh owners isolate demand from previous readers' retained allocations.
    // Report subsystem deltas separately from logical upload payloads. In
    // particular RayTracing includes BVH, instance and material resources.
    for (bool pages : {false, true}) {
        std::array<std::int64_t, 4> source_bytes{};
        for (unsigned readers : {0U, 1U, 2U, 3U}) {
            bool const maps = (readers & 1U) != 0;
            bool const rays = (readers & 2U) != 0;
            SCOPED_TRACE(std::format("pages={} maps={} rays={}", pages, maps, rays));
            auto     resources = std::make_shared<RenderResources>(device);
            Renderer view(device, test::shader_assets(), resources);
            view.resize(128, 80);
            auto frame = geometry_fixture_options(Output::SurfaceId);
            frame.output = Output::Lighting;
            frame.direct_diffuse = true;
            frame.gpu_geometry = frame.mesh_cluster_culling = pages;
            frame.gpu_frustum_culling = true;
            frame.mesh_page_budget_kib = pages ? 32768U : 0U;
            frame.static_mesh_lod_error_pixels = pages ? .001F : 0.F;
            frame.technique = maps ? Technique::Hard : Technique::Off;
            frame.paged_local_shadows = maps;
            frame.diffuse_indirect = rays ? scene::DiffuseIndirect::Probes : scene::DiffuseIndirect::Off;
            device.wait_idle();
            auto const before = device.gpu_memory_snapshot();
            view.set_capture_world(world, {&frame, 1});
            view.draw(world.camera, frame);
            auto const& plan = view.frame_plan();
            ASSERT_TRUE(plan.available());
            ASSERT_EQ(plan.effective.gpu_geometry, pages);
            ASSERT_EQ(plan.pass(Stage::LocalShadows).required, maps);
            ASSERT_EQ(plan.pass(Stage::Probes).required, rays);
            auto const first = view.latest_completed_frame();
            ASSERT_TRUE(first);
            auto const uploads = first->geometry_updates;
            auto const visibility = view.mesh_lods().paging.visibility;
            view.draw(world.camera, frame);
            device.wait_idle();
            auto const steady = view.latest_completed_frame();
            ASSERT_TRUE(steady);
            EXPECT_EQ(steady->geometry_updates.repacks, 0U);
            EXPECT_EQ(steady->geometry_updates.upload_bytes, 0U);
            auto const after = device.gpu_memory_snapshot();
            auto       delta = [&](Group group) {
                return std::int64_t(after.subsystem(group).allocated_bytes) - std::int64_t(before.subsystem(group).allocated_bytes);
            };
            source_bytes[readers] = delta(Group::Geometry);
            EXPECT_EQ(bool(resources->find_mesh(source)), !pages || maps);
            EXPECT_EQ(delta(Group::MeshPages) > 0, pages);
            if (rays)
                EXPECT_GT(delta(Group::RayTracing), 0);
            if (visibility.resident_views)
                EXPECT_EQ(visibility.payload_bytes, 0U);
            std::cout << std::format(
                "relief_residency pages={} maps={} rays={} source_cpu={} geometry={} mesh_pages={} scene={} visibility={} "
                "ray_tracing={} shadows={} resident_views={} visibility_payload={} visibility_headers={} ray_upload={} ray_copy={}\n",
                pages, maps, rays, assets::mesh_geometry_bytes(source), delta(Group::Geometry), delta(Group::MeshPages),
                delta(Group::Scene), delta(Group::Visibility), delta(Group::RayTracing), delta(Group::Shadows), visibility.resident_views,
                visibility.payload_bytes, visibility.header_bytes, uploads.upload_bytes, uploads.gpu_copy_bytes);
        }
        EXPECT_EQ(source_bytes[1], source_bytes[3]);
        EXPECT_EQ(source_bytes[2], source_bytes[0]);
        EXPECT_GT(source_bytes[3], 0);
        if (pages)
            EXPECT_EQ(source_bytes[0], 0);
        else
            EXPECT_EQ(source_bytes[0], source_bytes[3]);
    }
}

TEST(RendererGeometryComparisonGpu, ReliefReaderOrder) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto const       world = relief_readers();
    std::array       cameras{world.camera, world.camera};
    cameras[0].position.x = -3;
    cameras[1].position.x = 3;
    std::array<GeometryTruth, 2> control;
    std::uint64_t                source_hash = 0, pose_hash = 0;
    for (bool reverse : {false, true}) {
        auto     resources = std::make_shared<RenderResources>(device);
        Renderer left(device, test::shader_assets(), resources), right(device, test::shader_assets(), resources);
        left.resize(128, 80);
        right.resize(128, 80);
        for (unsigned readers : {0U, 1U, 2U, 3U}) {
            bool const maps = (readers & 1U) != 0;
            bool const rays = (readers & 2U) != 0;
            for (unsigned step : {0U, 1U}) {
                unsigned const i = reverse ? 1U - step : step;
                SCOPED_TRACE(std::format("reverse={} readers={} view={}", reverse, readers, i));
                auto& view = i ? right : left;
                auto  frame = geometry_fixture_options(Output::VisibilityRow);
                frame.capture_guides = true;
                frame.capture_occlusion_counts = true;
                frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
                frame.static_mesh_lod_error_pixels = .001F;
                frame.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
                frame.mesh_page_budget_kib = i ? 32768U : 1U;
                if (readers) {
                    frame.output = Output::Lighting;
                    frame.direct_diffuse = true;
                    frame.technique = maps ? Technique::Hard : Technique::Off;
                    frame.paged_local_shadows = maps;
                    if (rays)
                        frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
                }
                auto snapshot = world;
                snapshot.camera = cameras[i];
                view.set_capture_world(std::move(snapshot), {&frame, 1});
                view.draw(cameras[i], frame);
                auto const& plan = view.frame_plan();
                ASSERT_TRUE(plan.available() && plan.effective.gpu_geometry);
                EXPECT_EQ(plan.pass(Stage::LocalShadows).required, maps);
                EXPECT_EQ(plan.pass(Stage::Probes).required, rays);
                EXPECT_EQ(view.mesh_lods().paging.resident > 0, i == 1);
                auto const trace = view.capture_geometry_trace();
                ASSERT_TRUE(trace.culling);
                ASSERT_EQ(trace.command_pixels.size(), trace.culling->rows.size());
                ASSERT_GT(trace.surface_revision, 0U);
                EXPECT_EQ(std::accumulate(trace.command_pixels.begin(), trace.command_pixels.end(), std::uint64_t{}), 128U * 80U);
                for (std::size_t command = 0; command < trace.command_pixels.size(); ++command)
                    if (trace.command_pixels[command])
                        EXPECT_TRUE(trace.culling->rows[command].submitted);
                std::uint64_t winners = 0;
                bool          offscreen = false;
                for (auto const& row : trace.rows) {
                    EXPECT_EQ(row.key.primitive, 17U);
                    EXPECT_NE(row.logical.placement, 0U);
                    EXPECT_NE(row.logical.section, 0U);
                    if (!row.logical.readers.camera)
                        EXPECT_EQ(row.key.page, 0U);
                    if (row.logical.readers.caster)
                        EXPECT_TRUE(row.casts_shadows);
                    EXPECT_NE(row.geometry_hash, 0U);
                    if (!source_hash)
                        source_hash = row.source_hash;
                    EXPECT_NE(row.source_hash, 0U);
                    EXPECT_EQ(row.source_hash, source_hash);
                    if (!pose_hash)
                        pose_hash = row.pose_hash;
                    EXPECT_NE(row.pose_hash, 0U);
                    EXPECT_EQ(row.pose_hash, pose_hash);
                    EXPECT_NE(row.material_hash, 0U);
                    if (row.key.entity == 2) {
                        offscreen = true;
                        EXPECT_EQ(row.winning_pixels, 0U);
                    }
                    if (row.winning_pixels) {
                        EXPECT_EQ(row.key.entity, 1U);
                        EXPECT_GT(row.submitted_indices, 0U);
                        EXPECT_NE(row.vertex_allocation, 0U);
                        EXPECT_NE(row.index_allocation, 0U);
                    }
                    winners += row.winning_pixels;
                }
                EXPECT_TRUE(offscreen);
                EXPECT_EQ(winners, 128U * 80U);
                GeometryTruth actual{view.capture_visibility().depth, view.capture_source_hits()};
                ASSERT_EQ(actual.hits.size(), 128U * 80U);
                EXPECT_TRUE(std::ranges::all_of(actual.hits, [](auto const& hit) { return hit.entity == 1 && hit.primitive == 17; }));
                if (!readers && !reverse)
                    control[i] = actual;
                else
                    check_geometry_truth(control[i], actual);
                if (rays) {
                    auto const hit = view.trace_shadow_segment({20.03F, .01F, -1}, {20.03F, .01F, 1});
                    ASSERT_EQ(hit.status, ShadowSegmentStatus::Blocked);
                    EXPECT_EQ(hit.entity, 2U);
                    EXPECT_EQ(hit.primitive, 17U);
                    EXPECT_EQ(hit.source_triangle, 2U * (64 * 128 + 64));
                    EXPECT_EQ(view.trace_shadow_segment({20.03F, .01F, -1}, {20.03F, .01F, -.1F}).status, ShadowSegmentStatus::Clear);
                }
            }
        }
        device.wait_idle();
    }
}

TEST(RendererGeometryComparisonGpu, ReliefCaptureReadersFollowPlannedPasses) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto const       world = relief_readers();
    auto             geometry = geometry_fixture_options(Output::VisibilityRow);
    geometry.gpu_geometry = geometry.mesh_cluster_culling = geometry.gpu_frustum_culling = true;
    geometry.static_mesh_lod_error_pixels = .001F;
    geometry.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
    geometry.mesh_page_budget_kib = 1;
    // Both requests name the same map method. Only the lighting output
    // requires a shadow projection, including after a selection cache hit.
    geometry.technique = Technique::Hard;
    auto lighting = geometry;
    lighting.direct_diffuse = true;
    lighting.output = Output::Lighting;
    lighting.paged_local_shadows = true;
    for (bool reverse : {false, true}) {
        Renderer view(device, test::shader_assets());
        view.resize(128, 80);
        std::array requests{geometry, lighting};
        if (reverse)
            std::ranges::reverse(requests);
        view.set_capture_world(world, requests);
        for (auto const& frame : requests) {
            view.draw(world.camera, frame);
            ASSERT_TRUE(view.frame_plan().effective.gpu_geometry);
            bool const maps = frame.output == Output::Lighting;
            ASSERT_EQ(view.frame_plan().pass(Stage::LocalShadows).required, maps);
            auto const trace = view.capture_geometry_trace();
            EXPECT_EQ(
                std::ranges::count_if(
                    trace.rows, [](auto const& row) { return !row.logical.readers.camera && row.logical.readers.caster && !row.key.page; }),
                maps ? 2 : 0);
        }
    }
}

TEST(RendererGeometryComparisonGpu, ReliefMapDemandChangesWithCameraPages) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto const       world = relief_readers();
    Renderer         view(device, test::shader_assets());
    view.resize(128, 80);
    auto ray = geometry_fixture_options(Output::VisibilityRow);
    ray.output = Output::Lighting;
    ray.direct_diffuse = true;
    ray.technique = Technique::Off;
    ray.diffuse_indirect = scene::DiffuseIndirect::Probes;
    ray.gpu_geometry = ray.mesh_cluster_culling = ray.gpu_frustum_culling = true;
    ray.static_mesh_lod_error_pixels = .001F;
    ray.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
    ray.mesh_page_budget_kib = 1;
    auto both = ray;
    both.mesh_page_budget_kib = 32768;
    both.technique = Technique::Hard;
    both.paged_local_shadows = true;
    std::array requests{ray, both, ray, both};
    view.set_capture_world(world, requests);
    for (auto const& frame : requests) {
        view.draw(world.camera, frame);
        bool const maps = frame.technique == Technique::Hard;
        ASSERT_TRUE(view.frame_plan().pass(Stage::Probes).required);
        ASSERT_EQ(view.frame_plan().pass(Stage::LocalShadows).required, maps);
        EXPECT_EQ(view.mesh_lods().paging.resident > 0, maps);
        auto const trace = view.capture_geometry_trace();
        unsigned   sources = 0;
        for (auto const& row : trace.rows) {
            if (row.key.page)
                continue;
            ++sources;
            EXPECT_TRUE(row.logical.readers.rays);
            EXPECT_FALSE(row.logical.readers.camera);
            EXPECT_EQ(row.logical.readers.caster, maps);
            EXPECT_EQ(row.vertex_allocation != 0, maps);
            EXPECT_EQ(row.index_allocation != 0, maps);
        }
        EXPECT_EQ(sources, 2U);
    }
}

TEST(RendererGeometryComparisonGpu, ReliefCameraChangesPreserveFixedReaders) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             shared = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), shared), exact(device, test::shader_assets());
    view.resize(128, 80);
    exact.resize(128, 80);
    auto const world = relief_readers();
    auto       control = geometry_fixture_options(Output::VisibilityRow);
    control.gpu_frustum_culling = false;
    exact.set_capture_world(world, {&control, 1});
    exact.draw(world.camera, control);
    ASSERT_TRUE(exact.frame_plan().available());
    ASSERT_FALSE(exact.frame_plan().effective.gpu_geometry);
    GeometryTruth const truth{exact.capture_visibility().depth, exact.capture_source_hits()};
    ASSERT_EQ(truth.hits.size(), 128U * 80U);
    ASSERT_TRUE(std::ranges::all_of(truth.hits, [](auto const& hit) { return hit.entity == 1 && hit.triangle != ~0U; }));

    // At (20 + 1/32, 1/64), the offscreen sheet's center cell has barycentric
    // weights (1/2, 1/4, 1/4). Bracket the exact triangle within 0.1 mm.
    constexpr unsigned triangle = 2U * (64 * 128 + 64);
    auto const&        mesh = *world.sections.at(1).mesh;
    auto               z = [&](unsigned corner) { return mesh.vertices[mesh.indices[triangle * 3 + corner]].position.z; };
    float const        depth = .5F * z(0) + .25F * (z(1) + z(2));
    auto               check_offscreen_ray = [&](scene::EntityId offscreen) {
        float const x = (offscreen == 2 ? 20.F : 0.F) + .03125F;
        auto        segment = [&](float end) { return view.trace_shadow_segment({x, .015625F, -1}, {x, .015625F, end}); };
        ASSERT_EQ(segment(depth - .0001F).status, ShadowSegmentStatus::Clear);
        auto const hit = segment(depth + .0001F);
        ASSERT_EQ(hit.status, ShadowSegmentStatus::Blocked);
        EXPECT_EQ(hit.entity, offscreen);
        EXPECT_EQ(hit.primitive, 17U);
        EXPECT_EQ(hit.source_triangle, triangle);
    };
    auto check_reuse = [](Renderer const& reader) {
        EXPECT_FALSE(reader.frame_plan().executes(Stage::LocalShadows));
        EXPECT_EQ(reader.local_shadow_pages().updated_pages, 0U);
        auto const completed = reader.latest_completed_frame();
        ASSERT_TRUE(completed && completed->frame_id == reader.last_recorded_frame_id());
        EXPECT_EQ(completed->geometry_updates.repacks, 0U);
        EXPECT_EQ(completed->geometry_updates.upload_bytes, 0U);
        // Only the last publication carries TLAS counters. After setup this
        // synchronous camera turn must never hide an earlier update.
        ASSERT_LE(completed->geometry_updates.publications, 1U);
        if (completed->geometry_updates.publications) {
            auto const& uploads = completed->workload.uploads;
            EXPECT_EQ(uploads.ray_blas_builds, 0U);
            EXPECT_EQ(uploads.ray_blas_refits, 0U);
            EXPECT_FALSE(uploads.ray_blas_uploaded);
            EXPECT_FALSE(uploads.ray_tlas_rebuilt);
            EXPECT_FALSE(uploads.ray_tlas_refitted);
        }
    };

    FrameOptions frame;
    frame.technique = Technique::Hard;
    frame.paged_local_shadows = true;
    frame.ambient_occlusion = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    frame.capture_guides = frame.capture_occlusion_counts = true;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
    frame.mesh_page_budget_kib = 32768;
    view.set_capture_world(world, {&frame, 1});
    struct Step {
        float    x, tolerance;
        unsigned budget;
        float    distance = 2;
    };
    std::uint64_t                   full_indices = 0;
    std::array<GeometryTraceRow, 2> sources{};
    std::uint64_t                   wide_indices = 0;
    for (auto [x, tolerance, budget, distance] :
         {Step{0, .001F, 32768}, Step{0, 128, 32768}, Step{0, .001F, 1}, Step{7.5F, .001F, 1}, Step{7.5F, .001F, 32768},
          Step{0, .001F, 32768, 6}, Step{0, .001F, 1, 6}, Step{0, .001F, 32768}}) {
        SCOPED_TRACE(std::format("x={} distance={} tolerance={} budget={}", x, distance, tolerance, budget));
        auto camera = world.camera;
        camera.position.x = x;
        camera.position.z = -distance;
        frame.static_mesh_lod_error_pixels = tolerance;
        frame.mesh_page_budget_kib = budget;
        view.draw(camera, frame);
        auto const& plan = view.frame_plan();
        ASSERT_TRUE(plan.available() && plan.effective.gpu_geometry);
        ASSERT_TRUE(plan.pass(Stage::LocalShadows).required && plan.pass(Stage::Probes).required);
        auto const& pages = view.mesh_lods().paging;
        auto const  first = !full_indices;
        if (first) {
            ASSERT_TRUE(plan.executes(Stage::LocalShadows));
            ASSERT_GT(view.local_shadow_pages().updated_pages, 0U);
        } else {
            ASSERT_NO_FATAL_FAILURE(check_reuse(view));
            EXPECT_EQ(pages.preparation.assemble_ms, 0.);
            EXPECT_TRUE(pages.preparation.page_patch || !pages.preparation.publish_ms);
        }
        EXPECT_EQ(pages.resident > 0, budget > 1);
        auto const trace = view.capture_geometry_trace();
        ASSERT_TRUE(trace.culling);
        std::uint64_t           submitted = 0;
        std::array<unsigned, 2> source_rows{};
        for (auto const& row : trace.rows) {
            ASSERT_TRUE(row.key.entity == 1 || row.key.entity == 2);
            EXPECT_EQ(row.key.primitive, 17U);
            submitted += row.submitted_indices;
            if (row.key.entity == 2)
                EXPECT_EQ(row.winning_pixels, 0U);
            if (row.key.page)
                continue;
            auto const slot = row.key.entity - 1;
            ++source_rows[slot];
            if (first)
                sources[slot] = row;
            auto const& original = sources[slot];
            EXPECT_EQ(row.logical.placement, original.logical.placement);
            EXPECT_EQ(row.logical.section, original.logical.section);
            EXPECT_EQ(row.key, original.key);
            EXPECT_EQ(row.material_hash, original.material_hash);
            EXPECT_EQ(row.transform_hash, original.transform_hash);
            EXPECT_EQ(row.geometry_hash, original.geometry_hash);
            EXPECT_EQ(row.source_hash, original.source_hash);
            EXPECT_EQ(row.pose_hash, original.pose_hash);
        }
        EXPECT_EQ(source_rows[0], 1U);
        EXPECT_EQ(source_rows[1], 1U);
        ASSERT_GT(submitted, 0U);
        if (first)
            full_indices = submitted;
        GeometryTruth actual{view.capture_visibility().depth, view.capture_source_hits()};
        std::cout << std::format("relief x={} distance={} tolerance={} budget={} indices={}\n", x, distance, tolerance, budget, submitted);
        if (distance == 6) {
            exact.draw(camera, control);
            GeometryTruth const wide{exact.capture_visibility().depth, exact.capture_source_hits()};
            if (budget > 1) {
                wide_indices = submitted;
                check_geometry_truth(wide, actual);
            } else {
                EXPECT_LT(submitted, wide_indices);
                EXPECT_NE(actual.depth, wide.depth);
            }
        } else if (x != 0) {
            EXPECT_GT(std::ranges::count(actual.hits, 0U, &Renderer::SourceHit::entity), 0);
            EXPECT_GT(std::ranges::count(actual.hits, 1U, &Renderer::SourceHit::entity), 0);
        } else if (budget > 1 && tolerance < 1) {
            check_geometry_truth(truth, actual);
        } else {
            // Pinned roots can cover more offscreen area than fine clusters.
            if (budget > 1)
                EXPECT_LT(submitted, full_indices);
            else
                EXPECT_GT(pages.over_budget, 0U);
            EXPECT_NE(actual.depth, truth.depth);
        }
        ASSERT_NO_FATAL_FAILURE(check_offscreen_ray(2));
    }

    // Pivot between the two sheets. At 12 degrees vertical FOV even
    // the outer rays hit the selected sheet inside its 16 x 8 m bounds.
    // Force the reduced cut at the same pose and budget as recovery.
    // Collapsing the camera pages into the source can change instance
    // slots but must leave the fixed casters and ray triangles intact.
    enum class Cut { Funded, Recovered, Reduced };
    struct Turn {
        scene::EntityId target;
        Cut             cut;
    };
    auto camera = world.camera;
    camera.position = {10, 0, -12};
    camera.vertical_fov_degrees = 12.F;
    frame.static_mesh_lod_error_pixels = .00001F;
    frame.shadow_receiver = ShadowReceiverRequest{64, 40, 1};
    constexpr std::array turns{Turn{1, Cut::Funded},  Turn{1, Cut::Recovered}, Turn{2, Cut::Recovered}, Turn{2, Cut::Reduced},
                               Turn{1, Cut::Reduced}, Turn{1, Cut::Recovered}, Turn{1, Cut::Funded}};
    auto const           select_turn = [&](scene::EntityId target, Cut cut) {
        camera.yaw = std::atan2(target == 1 ? -10.F : 10.F, 12.F);
        frame.mesh_page_budget_kib = cut == Cut::Funded ? 32768U : 1U;
        frame.recover_mesh_detail = cut != Cut::Reduced;
    };
    auto const check_rows = [](GeometryTrace const& trace, auto const& sections, Cut cut) {
        // Recovery removes the entire camera suffix. Both other cuts must
        // grow it back without moving any of the physical ray slots.
        ASSERT_GE(trace.rows.size(), sections.size());
        EXPECT_EQ(trace.rows.size() == sections.size(), cut == Cut::Recovered);
        for (std::size_t i = 0; i < trace.rows.size(); ++i) {
            auto const& row = trace.rows[i];
            EXPECT_EQ(row.logical.readers.rays, i < sections.size());
            EXPECT_EQ(row.key.page == 0, i < sections.size());
            if (i < sections.size()) {
                EXPECT_EQ(row.key.entity, sections[i].id);
            } else {
                EXPECT_TRUE(row.logical.readers.camera);
            }
        }
    };
    for (auto [target, cut] : turns) {
        SCOPED_TRACE(std::format("target={} cut={}", target, static_cast<int>(cut)));
        select_turn(target, cut);
        auto const revision = view.world_revision();
        view.draw(camera, frame);
        auto const& plan = view.frame_plan();
        ASSERT_TRUE(plan.available() && plan.effective.gpu_geometry);
        ASSERT_TRUE(plan.pass(Stage::LocalShadows).required && plan.pass(Stage::Probes).required);
        ASSERT_NO_FATAL_FAILURE(check_reuse(view));
        ASSERT_NO_FATAL_FAILURE(check_offscreen_ray(target == 1 ? 2 : 1));
        auto const invalidation = view.world_changes().since(revision, scene::ChangeConsumer::ShadowCasters);
        EXPECT_FALSE(invalidation.full);
        EXPECT_EQ(invalidation.count, 0U);
        auto const receiver = view.shadow_receiver(*frame.shadow_receiver);
        ASSERT_TRUE(receiver && receiver->receiver);
        EXPECT_EQ(receiver->receiver->entity, target);
        EXPECT_EQ(receiver->source, ReceiverSource::Map);
        auto const& pages = view.mesh_lods().paging;
        EXPECT_EQ(pages.routing.recovered > 0, cut == Cut::Recovered);
        EXPECT_EQ(pages.recovery_growth_bytes, 0U);
        EXPECT_EQ(pages.unmet_pages > 0, cut == Cut::Reduced);
        EXPECT_EQ(pages.resident > 0, cut == Cut::Funded);
        auto const trace = view.capture_geometry_trace();
        ASSERT_NO_FATAL_FAILURE(check_rows(trace, world.sections, cut));
        for (auto const& row : trace.rows) {
            if (row.winning_pixels) {
                EXPECT_EQ(row.key.entity, target);
                EXPECT_EQ(row.key.page == 0, cut == Cut::Recovered);
            }
        }
        GeometryTruth const actual{view.capture_visibility().depth, view.capture_source_hits()};
        ASSERT_EQ(actual.hits.size(), 128U * 80U);
        ASSERT_TRUE(std::ranges::all_of(actual.hits, [&](auto const& hit) { return hit.entity == target && hit.primitive == 17; }));
        exact.draw(camera, control);
        GeometryTruth const expected{exact.capture_visibility().depth, exact.capture_source_hits()};
        if (cut == Cut::Reduced) {
            EXPECT_TRUE(std::ranges::any_of(actual.hits, [](auto const& hit) { return hit.triangle == ~0U; }));
            EXPECT_NE(actual.depth, expected.depth);
        } else {
            check_geometry_truth(expected, actual);
        }
    }

    // Keep the map view's exact source buffers resident so the ray-only
    // reader can recover the same two sheets under the 1 KiB page budget.
    Renderer rays(device, test::shader_assets(), shared);
    rays.resize(128, 80);
    auto lit = world;
    lit.camera = camera;
    for (auto& sheet : lit.sections) {
        sheet.casts_shadows = false;
    }
    // Halfway to the light, the two center segments pass near (0,5,-5)
    // and (10,5,-5). Only the first intersects the off-screen box.
    lit.lights.front().position = {0, 10, -10};
    auto blocker = test::section(3);
    blocker.material.double_sided = true;
    test::set_scale(blocker, {2, 2, 1});
    test::set_translation(blocker, {0, 5, -5});
    blocker.bounds = test::bounds(blocker);
    lit.bounds.max.y = blocker.bounds.max.y;
    lit.bounds.min.z = blocker.bounds.min.z;
    lit.sections.insert(lit.sections.begin(), blocker);
    frame.technique = Technique::RayTraced;
    frame.paged_local_shadows = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.ray_build.asynchronous = false;
    rays.set_capture_world(lit, {&frame, 1});
    for (std::size_t i = 0; i < turns.size(); ++i) {
        auto const [target, cut] = turns[i];
        SCOPED_TRACE(std::format("ray target={} cut={}", target, static_cast<int>(cut)));
        select_turn(target, cut);
        rays.draw(camera, frame);
        auto const& plan = rays.frame_plan();
        ASSERT_TRUE(plan.available() && plan.effective.gpu_geometry);
        ASSERT_EQ(plan.visibility.effective, FrameProvider::RayTracedShadows);
        ASSERT_FALSE(plan.pass(Stage::LocalShadows).required);
        if (i) {
            ASSERT_NO_FATAL_FAILURE(check_reuse(rays));
            if ((turns[i - 1].cut == Cut::Recovered) != (cut == Cut::Recovered)) {
                EXPECT_EQ(rays.latest_completed_frame()->geometry_updates.publications, 1U);
            }
        }
        auto const trace = rays.capture_geometry_trace();
        ASSERT_NO_FATAL_FAILURE(check_rows(trace, lit.sections, cut));
        EXPECT_EQ(trace.rows.front().winning_pixels, 0U);
        auto const sample = rays.shadow_receiver(*frame.shadow_receiver);
        ASSERT_TRUE(sample && sample->receiver);
        EXPECT_EQ(sample->receiver->entity, target);
        ASSERT_EQ(sample->source, ReceiverSource::Ray);
        bool const blocked = target == 1;
        EXPECT_EQ(sample->ray_result, blocked ? ReceiverOcclusion::Blocked : ReceiverOcclusion::Clear);
        EXPECT_FLOAT_EQ(sample->sample.visibility, blocked ? 0.F : 1.F);
        ASSERT_EQ(sample->caster.has_value(), blocked);
        if (blocked) {
            EXPECT_EQ(sample->caster->entity, blocker.id);
        }
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, ReliefCasterEditDependencies) {
    using namespace renderer;
    using namespace DirectX;
    graphics::Device device(test::validation());
    for (bool directional : {false, true}) {
        SCOPED_TRACE(directional);
        Renderer view(device, test::shader_assets());
        view.resize(128, 80);
        auto world = relief_readers();
        world.camera.far_distance_m = 20;
        // The line from the center to the light crosses z=-1 at (2/3,1/3).
        // Keep the receiver's cut independent of the only blocker.
        for (auto& receiver : world.sections)
            receiver.casts_shadows = false;
        auto& light = world.lights.front();
        if (directional) {
            light.kind = scene::LightKind::Directional;
            XMStoreFloat3(&light.properties.direction, XMVector3Normalize(XMLoadFloat3(&light.position)));
        }
        auto& blocker = world.sections.emplace_back(test::section(3, assets::PrimitiveKind::Plane));
        XMStoreFloat4x4(&blocker.transform, XMMatrixScaling(.5F, 1, .5F) * XMMatrixRotationX(-XM_PIDIV2));
        blocker.material.double_sided = true;
        blocker.material.alpha_cutoff = .5F;
        blocker.material.opacity = 1;
        world.bounds.min.z = -1.1F;
        FrameOptions frame;
        frame.technique = Technique::Hard;
        frame.paged_local_shadows = !directional;
        frame.ambient_occlusion = false;
        frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
        frame.static_mesh_lod_error_pixels = .001F;
        frame.mesh_page_budget_kib = 32768;
        frame.shadow_receiver = ShadowReceiverRequest{64, 40, directional ? 0U : 1U};
        auto const       stage = directional ? Stage::Shadow : Stage::LocalShadows;
        GeometryTraceRow previous{};
        enum class Edit { Initial, Repeat, Move, Coverage, Color, WithinCoverage, BeyondCoverage };
        auto draw = [&](Edit edit, bool blocked) {
            SCOPED_TRACE(static_cast<int>(edit));
            auto const revision = view.world_revision();
            if (edit != Edit::WithinCoverage && edit != Edit::BeyondCoverage && edit != Edit::Repeat) {
                blocker.bounds = test::bounds(blocker);
                view.set_capture_world(world, {&frame, 1});
            }
            view.draw(world.camera, frame);
            auto const& plan = view.frame_plan();
            ASSERT_TRUE(plan.available() && plan.effective.gpu_geometry);
            ASSERT_TRUE(plan.pass(stage).required);
            bool const changed = edit == Edit::Move || edit == Edit::Coverage;
            bool const redraw = changed || edit == Edit::Initial || (directional && edit == Edit::BeyondCoverage);
            EXPECT_EQ(plan.executes(stage), redraw);
            if (!directional)
                EXPECT_EQ(view.local_shadow_pages().updated_pages != 0, redraw);
            if (edit != Edit::Initial) {
                auto const invalidation = view.world_changes().since(revision, scene::ChangeConsumer::ShadowCasters);
                EXPECT_FALSE(invalidation.full);
                EXPECT_EQ(invalidation.count != 0, changed);
                auto const completed = view.latest_completed_frame();
                ASSERT_TRUE(completed);
                EXPECT_EQ(completed->geometry_updates.repacks, 0U);
                EXPECT_EQ(completed->geometry_updates.upload_bytes, 0U);
            }
            auto const trace = view.capture_geometry_trace();
            auto const it = std::ranges::find_if(trace.rows, [](auto const& row) { return row.key.entity == 3 && !row.key.page; });
            ASSERT_NE(it, trace.rows.end());
            if (edit != Edit::Initial) {
                EXPECT_EQ(it->logical.placement, previous.logical.placement);
                EXPECT_EQ(it->logical.section, previous.logical.section);
                EXPECT_EQ(it->source_hash, previous.source_hash);
                EXPECT_EQ(it->transform_hash != previous.transform_hash, edit == Edit::Move);
                EXPECT_EQ(it->material_hash != previous.material_hash, edit == Edit::Coverage || edit == Edit::Color);
            }
            previous = *it;
            auto const hit = view.trace_shadow_segment({0, 0, -.1F}, light.position);
            bool const fixed_ray_blocked = blocker.transform._41 < 1.F && blocker.material.opacity >= blocker.material.alpha_cutoff;
            EXPECT_EQ(hit.status, fixed_ray_blocked ? ShadowSegmentStatus::Blocked : ShadowSegmentStatus::Clear);
            if (fixed_ray_blocked)
                EXPECT_EQ(hit.entity, 3U);
            auto const sample = view.shadow_receiver(*frame.shadow_receiver);
            ASSERT_TRUE(sample && sample->receiver);
            EXPECT_EQ(sample->receiver->entity, 1U);
            EXPECT_EQ(sample->source, ReceiverSource::Map);
            EXPECT_EQ(sample->sample.visibility, blocked ? 0.F : 1.F);
        };
        test::set_translation(blocker, {1.5F, 1.F / 3, -1});
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Initial, false));
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Repeat, false));
        test::set_translation(blocker, {2.F / 3, 1.F / 3, -1});
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Move, true));
        blocker.material.opacity = .25F;
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Coverage, false));
        blocker.material.opacity = 1;
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Coverage, true));
        blocker.material.base_color = {.8F, .1F, .05F};
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Color, true));
        world.camera.position.x = .15F;
        // A short translation stays inside cached cascade coverage.
        ASSERT_NO_FATAL_FAILURE(draw(Edit::WithinCoverage, true));
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Repeat, true));
        // The camera leaves that coverage and sees past the blocker. The
        // fixed world-space query still hits it and local projections stay put.
        world.camera.position.x = 3.F;
        ASSERT_NO_FATAL_FAILURE(draw(Edit::BeyondCoverage, false));
        ASSERT_NO_FATAL_FAILURE(draw(Edit::Repeat, false));
        device.wait_idle();
    }
}

TEST(RendererGeometryComparisonGpu, SphereShadowCutIsolation) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(160, 120);
    auto world = test::world();
    world.camera.position = {0, 0, -2};
    world.camera.far_distance_m = 8;
    auto& light = world.lights.front();
    light.kind = scene::LightKind::Directional;
    light.properties.direction = {.6F, 0, -.8F};
    light.properties.shadows = true;
    light.properties.intensity = 4;
    auto sphere = test::section(1, assets::PrimitiveKind::Sphere);
    // Both readers use a solid material. Share the vertices on the unused
    // UV seam and at the poles so this fixture can exercise two valid cuts
    // of the same sphere while the cooker preserves indexed boundaries.
    auto untextured = *sphere.mesh;
    untextured.texcoord_mask = 0;
    auto const canonical_zero = [](float value) { return value == 0.F ? 0.F : value; };
    for (auto& vertex : untextured.vertices) {
        auto const& p = vertex.position;
        auto const  position = DirectX::XMFLOAT3{canonical_zero(p.x), canonical_zero(p.y), canonical_zero(p.z)};
        vertex = {.position = position, .normal = {2.F * position.x, 2.F * position.y, 2.F * position.z}};
    }
    sphere.mesh = assets::weld_mesh_vertices(untextured);
    ASSERT_LT(sphere.mesh->vertices.size(), untextured.vertices.size());
    auto const geometry = assets::cook_virtual_geometry(sphere.mesh);
    ASSERT_TRUE(geometry.mesh);
    // Freeze a complete coarse cut so the receiver and caster can be
    // exchanged independently without camera-dependent admission.
    auto coarse = std::make_shared<assets::MeshAsset>(*geometry.mesh);
    coarse->indices.clear();
    for (auto index : assets::select_geometry_cut(geometry, {0, 0, 0, 1}, 1, 1e6F)) {
        auto const& group = geometry.groups.at(index);
        auto const  span = std::span(geometry.mesh->indices).subspan(group.first_index, group.index_count);
        coarse->indices.insert(coarse->indices.end(), span.begin(), span.end());
    }
    ASSERT_FALSE(coarse->indices.empty());
    ASSERT_LT(coarse->indices.size(), sphere.mesh->indices.size());
    FrameOptions frame;
    frame.technique = Technique::Hard;
    frame.ambient_occlusion = false;
    frame.capture_guides = true;
    frame.shadow_receiver = ShadowReceiverRequest{80, 60, 0};
    std::array<std::vector<std::uint8_t>, 2> depths;
    for (bool reduced_receiver : {false, true}) {
        for (bool reduced_caster : {false, true}) {
            float neutral = 0;
            for (bool red : {false, true}) {
                SCOPED_TRACE(std::format("receiver={} caster={} red={}", reduced_receiver, reduced_caster, red));
                auto receiver = sphere;
                if (red)
                    receiver.material.base_color = {.7F, 0, 0};
                auto caster = receiver;
                caster.readers.camera = false;
                caster.casts_shadows = true;
                receiver.readers = {.camera = true, .caster = false, .rays = false};
                receiver.casts_shadows = false;
                receiver.mesh_page = 1;
                if (reduced_receiver) {
                    receiver.mesh = coarse;
                    receiver.static_mesh_lod = 1;
                }
                if (reduced_caster)
                    caster.mesh = coarse;
                world.sections = {caster, receiver};
                test::publish(view, world, true);
                view.draw(world.camera, frame);
                auto const fresh = view.shadow_receiver(*frame.shadow_receiver);
                ASSERT_TRUE(fresh && fresh->receiver);
                EXPECT_EQ(fresh->receiver->page, 1U);
                auto const& s = fresh->sample;
                EXPECT_EQ(s.comparison.w, 1.F);
                EXPECT_EQ(s.next_cascade_weight, 0.F);
                EXPECT_EQ(s.visibility, s.comparison.y <= s.comparison.z ? 1.F : 0.F);
                // All four cuts represent the same convex, directly lit surface.
                EXPECT_EQ(s.visibility, 1.F);
                if (!red)
                    neutral = s.visibility;
                else
                    EXPECT_EQ(s.visibility, neutral);
                auto  depth = view.capture_visibility().depth;
                auto& control = depths[reduced_receiver ? 1 : 0];
                if (control.empty())
                    control = depth;
                else
                    EXPECT_EQ(control, depth);
                view.draw(world.camera, frame);
                auto const reused = view.shadow_receiver(*frame.shadow_receiver);
                ASSERT_TRUE(reused);
                EXPECT_FALSE(view.frame_plan().executes(Stage::Shadow));
                EXPECT_EQ(reused->sample.visibility, s.visibility);
                EXPECT_EQ(reused->sample.comparison.z, s.comparison.z);
                std::cout << std::format("sphere receiver={} caster={} red={} z={} comparison={} stored={} visibility={}\n",
                                         reduced_receiver, reduced_caster, red, s.position_m.z, s.comparison.y, s.comparison.z,
                                         s.visibility);
                // A bias that hides cross-cut acne must not also hide a
                // real blocker near the receiver. Put a caster-only slab
                // 5 cm up the light ray, keeping the camera sample fixed.
                auto blocker = test::section(2);
                blocker.readers.camera = false;
                blocker.readers.rays = false;
                test::set_scale(blocker, {.12F, .12F, .005F});
                test::set_translation(blocker, {s.position_m.x + .03F, s.position_m.y, s.position_m.z - .04F});
                world.sections.push_back(blocker);
                test::publish(view, world, true);
                view.draw(world.camera, frame);
                auto const occluded = view.shadow_receiver(*frame.shadow_receiver);
                ASSERT_TRUE(occluded && occluded->receiver);
                EXPECT_EQ(occluded->sample.visibility, 0.F);
                EXPECT_LT(occluded->sample.comparison.z, s.comparison.z);
            }
        }
    }
    EXPECT_NE(depths[0], depths[1]);
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, MaterialSignalsFollowGeometryCuts) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned side = 64;
    view.resize(side, side);
    auto world = textured_grid();
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 16;
    // Hit the first triangle of each sampled source cell at (.25,.25).
    // The displaced Z never enters orthographic UV interpolation.
    world.camera.position = {.03125F, .03125F, -7};
    auto& row = world.sections.front();
    row.primitive = 17;
    // UV1 swaps U and V. Its authored smooth frame intentionally differs
    // from the face derivative, so losing the chart during paging is visible.
    auto mesh = std::make_shared<assets::MeshAsset>(*row.mesh);
    mesh->texcoord_mask = 3;
    mesh->tangent_texcoord = 1;
    for (auto& v : mesh->vertices) {
        v.uv1 = {v.uv.y, v.uv.x};
        v.tangent = {.6F, .8F, 0, 1};
    }
    row.mesh = mesh;
    auto& material = row.material;
    material.base_color_texture = {};
    auto texture = [](bool normal) {
        core::RgbaImage image{8, 8, {}};
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) {
                auto const red = static_cast<std::uint8_t>(x % 2 ? 158 : 97);
                auto const green = static_cast<std::uint8_t>(normal ? (y % 2 ? 148 : 107) : 48 + 20 * x);
                auto const blue = static_cast<std::uint8_t>(normal ? 250 : 213 - 24 * y);
                image.pixels.insert(image.pixels.end(), {red, green, blue, 255});
            }
        return std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(image)});
    };
    material.normal_texture.image = texture(true);
    material.metallic_roughness_texture.image = texture(false);
    for (auto* binding : {&material.normal_texture, &material.metallic_roughness_texture})
        binding->sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    auto frame = geometry_fixture_options(Output::Normals);
    for (bool edit : {false, true}) {
        material.normal_texture.texcoord = edit ? 1 : 0;
        material.normal_scale = edit ? .5F : 1.F;
        material.metallic = edit ? .75F : 1.F;
        material.roughness = edit ? .625F : 1.F;
        material.metallic_roughness_texture.transform.offset = {edit ? .125F : 0.F, 0};
        struct Cut {
            unsigned budget;
            float    error;
            bool     ray;
        };
        for (auto cut : {Cut{1, .001F, false}, Cut{32768, .001F, false}, Cut{32768, 128.F, false}, Cut{1, .001F, false}, Cut{0, 0, true}}) {
            SCOPED_TRACE(testing::Message() << "edit " << edit << " budget " << cut.budget << " error " << cut.error);
            frame.primary_visibility = cut.ray ? scene::PrimaryVisibility::SoftwareRay : scene::PrimaryVisibility::Raster;
            frame.mesh_cluster_culling = frame.gpu_geometry = !cut.ray;
            frame.gpu_frustum_culling = true;
            frame.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
            frame.mesh_page_budget_kib = cut.budget;
            frame.static_mesh_lod_error_pixels = cut.error;
            if (cut.ray || cut.budget == 1)
                view.set_capture_world(world, {&frame, 1});
            for (auto output : {Output::Normals, Output::Metallic, Output::Roughness, Output::Uv0}) {
                SCOPED_TRACE(static_cast<int>(output));
                select_frame_output(frame, output);
                view.draw(world.camera, frame);
                ASSERT_TRUE(view.frame_plan().available());
                ASSERT_EQ(view.frame_plan().effective.software_primary(), cut.ray);
                ASSERT_EQ(view.frame_plan().effective.gpu_geometry, !cut.ray);
                auto const image = view.capture_linear(output);
                ASSERT_EQ(image.pixels.size(), side * side * 4);
                std::vector<Renderer::SourceHit> hits;
                if (!cut.ray) {
                    hits = view.capture_source_hits();
                    ASSERT_EQ(hits.size(), side * side);
                }
                unsigned proxies = 0;
                for (unsigned i = 0; i < side * side; ++i) {
                    unsigned const x = i % side, y = side - 1 - i / side;
                    unsigned const tx = x / 8, ty = y / 8;
                    if (!cut.ray) {
                        auto const& hit = hits[i];
                        ASSERT_EQ(hit.entity, row.id);
                        ASSERT_EQ(hit.primitive, row.primitive);
                        if (hit.triangle == ~0U)
                            ++proxies;
                        else
                            ASSERT_EQ(hit.triangle, 2 * ((2 * y + 1) * 128 + 2 * x + 1));
                    }
                    auto const* pixel = image.pixels.data() + 4 * i;
                    if (output == Output::Uv0) {
                        ASSERT_NEAR(pixel[0], (2 * x + 1.25) / 128, .0006);
                        ASSERT_NEAR(pixel[1], (2 * y + 1.25) / 128, .0006);
                    } else if (output == Output::Normals) {
                        // UV0 derives +X/+Y. UV1 uses (.6,.8) and (.8,-.6).
                        double const nx = ((edit ? ty : tx) % 2 ? 61. : -61.) * material.normal_scale;
                        double const ny = ((edit ? tx : ty) % 2 ? 41. : -41.) * material.normal_scale;
                        double const length = std::hypot(nx, ny, 245.);
                        ASSERT_NEAR(pixel[0], (edit ? .6 * nx + .8 * ny : nx) / length, .001);
                        ASSERT_NEAR(pixel[1], (edit ? .8 * nx - .6 * ny : ny) / length, .001);
                        ASSERT_NEAR(pixel[2], -245. / length, .001);
                    } else {
                        unsigned const column = (tx + unsigned(edit)) % 8;
                        double const   expected = output == Output::Metallic ? material.metallic * (213 - 24 * ty) / 255.
                                                                             : material.roughness * (48 + 20 * column) / 255.;
                        ASSERT_NEAR(pixel[0], expected, .001);
                    }
                }
                if (cut.budget == 1 || cut.error > 1)
                    EXPECT_GT(proxies, 0U);
                if (cut.budget == 32768 && cut.error < 1)
                    EXPECT_EQ(proxies, 0U);
            }
        }
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, RaySourceSurvivesCameraPageTransitions) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewport(device, test::shader_assets());
    viewport.resize(80, 48);
    auto world = textured_grid();
    world.sections.front().primitive = 17;
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::RayTraced;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.mesh_page_budget_kib = 1;
    frame.diffuse_indirect = scene::DiffuseIndirect::Probes;
    viewport.set_capture_world(world, {&frame, 1});
    bool initial = true;
    for (auto [budget, error] : {std::pair{1U, .001F}, {32768U, .001F}, {32768U, 128.F}, {32768U, .001F}, {1U, .001F}}) {
        frame.static_mesh_lod_error_pixels = error;
        frame.mesh_page_budget_kib = budget;
        viewport.draw(world.camera, frame);
        ASSERT_TRUE(viewport.frame_plan().effective.gpu_geometry);
        auto const completed = viewport.latest_completed_frame();
        ASSERT_TRUE(completed);
        if (!initial) {
            EXPECT_EQ(completed->geometry_updates.repacks, 0U);
            EXPECT_EQ(completed->geometry_updates.upload_bytes, 0U);
            EXPECT_TRUE(viewport.mesh_lods().paging.preparation.page_patch);
            EXPECT_EQ(viewport.mesh_lods().paging.preparation.assemble_ms, 0.);
        }
        initial = false;
        auto layouts = viewport.ray_mesh_layouts();
        ASSERT_EQ(layouts.size(), 1U);
        EXPECT_EQ(layouts.front().placements, 1U);
        EXPECT_EQ(layouts.front().triangles, 128U * 128U * 2U);
        auto const hit = viewport.trace_shadow_segment({.04F, .03F, -1.F}, {.04F, .03F, 1.F});
        ASSERT_EQ(hit.status, ShadowSegmentStatus::Blocked);
        EXPECT_EQ(hit.primitive, 17U);
        EXPECT_EQ(hit.source_triangle, 2U * (64 * 128 + 64));
        auto const projected = viewport.project_source(viewport.geometry_publication(), world.sections.front().surface_key(),
                                                       {.04F, .03F, -1.F}, {.04F, .03F, 1.F});
        ASSERT_EQ(projected.status, ProjectionStatus::Unique);
        EXPECT_EQ(projected.source_triangle, 2U * (64 * 128 + 64));
        // The 0.125 m grid cell has weights 0.44, 0.24 and 0.32.
        double const z =
            .125 * (.44 * std::sin(16.) * std::cos(16.) + .24 * std::sin(16.) * std::cos(16.25) + .32 * std::sin(16.25) * std::cos(16.));
        EXPECT_NEAR(projected.position_m.z, z, 1e-6);
        EXPECT_EQ(viewport.mesh_lods().paging.resident > 0, budget > 1);
    }
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, ReplacedRoughnessSurvivesCameraPageTransition) {
    using namespace renderer;
    using namespace assets;
    constexpr unsigned size = 257, center = size * size / 2;
    constexpr unsigned extent = 512;
    constexpr unsigned center_triangle = 2 * (64 * 128 + 64);
    auto const         texture = [](std::uint8_t base) {
        core::RgbaImage image{extent, extent, {}};
        image.pixels.reserve(extent * extent * 4U);
        for (unsigned y = 0; y < extent; ++y) {
            for (unsigned x = 0; x < extent; ++x) {
                image.pixels.insert(image.pixels.end(), {255, static_cast<std::uint8_t>(base + 8U * (x % 8U)), 0, 255});
            }
        }
        auto source = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_texture_png(image)});
        return Texture2DAsset{.image = std::move(source), .color_space = TextureColorSpace::Linear};
    };

    AssetDatabase assets;
    auto const    original = texture(16), superseded = texture(80), edited = texture(160);
    auto const    texture_id = assets.create("Roughness", original);
    MaterialAsset paint{};
    paint.surface.roughness = 1.F;
    paint.surface.double_sided = true;
    auto const material_id = assets.create("Paged paint", paint);
    assets.set_material_texture(
        material_id, "metallic_roughness_texture",
        AssetTextureBinding{.texture = texture_id,
                            .sampling = {TextureFilter::Nearest, TextureFilter::Nearest, TextureMipFilter::Nearest}});

    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         view(device, test::shader_assets(), resources);
    Renderer         old_reader(device, test::shader_assets(), resources);
    view.resize(size, size);
    old_reader.resize(size, size);
    auto  world = textured_grid();
    auto& row = world.sections.front();
    row.primitive = 17;
    row.material = assets.resolve_material(material_id);
    world.bounds = row.bounds;
    world.lights.front().properties.shadows = false;
    world.lights.front().properties.direction = {0, 0, -1};
    auto distant = world.camera;
    distant.projection_kind = scene::CameraProjection::Orthographic;
    // The center has u=v=257/512 on both cuts and is inside source
    // triangle 2*(64*128+64), away from the cell diagonal.
    distant.position = {.03125F, .03125F, -7.F};
    distant.orthographic_width_m = distant.orthographic_height_m = 16.F * size / 60.F;
    auto close = distant;
    close.orthographic_width_m = close.orthographic_height_m = 16.F * size / 200.F;
    world.camera = distant;

    FrameOptions coarse{.technique = Technique::Off, .ambient_occlusion = false};
    coarse.gpu_geometry = coarse.mesh_cluster_culling = coarse.gpu_frustum_culling = true;
    coarse.static_mesh_lod_error_pixels = .001F;
    coarse.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
    coarse.mesh_page_budget_kib = 1;
    coarse.material_mip_upload_kib = 512;
    coarse.capture_guides = true;
    coarse.diffuse_indirect = scene::DiffuseIndirect::Off;
    coarse.specular_indirect = scene::SpecularIndirect::Off;
    auto detail = coarse;
    detail.mesh_page_budget_kib = 32768;
    // Leave C's coarse texture visible during the first detail page draw.
    // The first finer 128x128 level cannot finish on a 1 KiB transfer.
    detail.material_mip_upload_kib = 1;

    auto const check_drawn = [&](Renderer& reader, unsigned triangle, unsigned mip, unsigned green) {
        auto const& plan = reader.frame_plan();
        ASSERT_TRUE(plan.available());
        ASSERT_TRUE(plan.effective.gpu_geometry);
        ASSERT_TRUE(plan.effective.visibility_buffer());
        auto const& pages = reader.mesh_lods().paging;
        ASSERT_EQ(pages.pending_sources, 0U);
        if (triangle == ~0U) {
            EXPECT_EQ(pages.resident, 0U);
        } else {
            EXPECT_GT(pages.resident, 0U);
        }
        auto const hit = reader.capture_source_hits().at(center);
        ASSERT_EQ(hit.entity, row.id);
        ASSERT_EQ(hit.primitive, row.primitive);
        ASSERT_EQ(hit.triangle, triangle);
        auto const& mips = reader.material_mips();
        ASSERT_EQ(mips.streamed, 1U);
        ASSERT_EQ(mips.resident_mip, mip);
        // The roughness guide comes from the same Lighting frame as the
        // winning face. Drawing Output::Roughness would pin the texture.
        auto const image = reader.capture_linear(Output::Normals);
        EXPECT_NEAR(image.pixels.at(4 * center + 3), green / 255., .001);
    };
    auto const replace = [&](Texture2DAsset const& source, scene::Camera const& camera, FrameOptions const& frame) {
        assets.replace(texture_id, source);
        row.material = assets.resolve_material(material_id);
        world.camera = camera;
        return view.set_interactive_world(world, frame);
    };

    view.set_interactive_world(world, coarse);
    EXPECT_EQ(old_reader.set_interactive_world(world, coarse).texture_uploads, 0U);
    view.draw(distant, coarse);
    ASSERT_NO_FATAL_FAILURE(settle_pages(view, distant, coarse));
    ASSERT_NO_FATAL_FAILURE(check_drawn(view, ~0U, 3U, 16 + 28));

    auto const b = replace(superseded, distant, coarse);
    EXPECT_EQ(b.texture_uploads, 1U);
    EXPECT_EQ(b.mesh_uploads, 0U);
    view.draw(distant, coarse);
    ASSERT_NO_FATAL_FAILURE(check_drawn(view, ~0U, 3U, 80 + 28));
    view.prepare(close, coarse);
    ASSERT_EQ(view.mesh_lods().paging.resident, 0U);
    ASSERT_EQ(view.material_mips().pending, 1U);
    ASSERT_GT(view.material_mips().pending_bytes, 0U);

    // Supersede B and admit detail pages in the same world update, before
    // another prepare can publish B's completed mip descriptor.
    EXPECT_EQ(replace(edited, close, detail).texture_uploads, 1U);
    view.draw(close, detail);
    ASSERT_NO_FATAL_FAILURE(check_drawn(view, center_triangle, 3U, 160 + 28));

    detail.material_mip_upload_kib = 512;
    for (unsigned i = 0; i < 4 && (view.material_mips().resident_mip != 1U || view.material_mips().pending); ++i) {
        view.draw(close, detail);
    }
    ASSERT_EQ(view.material_mips().pending, 0U);
    ASSERT_NO_FATAL_FAILURE(check_drawn(view, center_triangle, 1U, 160 + 4));

    old_reader.draw(distant, coarse);
    ASSERT_NO_FATAL_FAILURE(settle_pages(old_reader, distant, coarse));
    ASSERT_NO_FATAL_FAILURE(check_drawn(old_reader, ~0U, 3U, 16 + 28));
    // Rebind A on the same asset ID while the old view still uses it.
    EXPECT_EQ(replace(original, distant, coarse).texture_uploads, 0U);
    view.draw(distant, coarse);
    ASSERT_NO_FATAL_FAILURE(check_drawn(view, ~0U, 3U, 16 + 28));
}

TEST(RendererGeometryComparisonGpu, ReferenceReplacesCoarsePagesWithAuthoredTriangles) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewport(device, test::shader_assets()), fresh(device, test::shader_assets());
    viewport.resize(80, 48);
    fresh.resize(80, 48);
    auto world = textured_grid();
    world.sections.front().primitive = 17;
    FrameOptions frame;
    frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
    frame.technique = Technique::Off;
    frame.static_mesh_lod_error_pixels = .001F;
    frame.recover_mesh_detail = false; // Exercise the page cut even with a retained source.
    frame.mesh_page_budget_kib = 1;
    viewport.set_interactive_world(world, frame);
    viewport.draw(world.camera, frame);
    settle_pages(viewport, world.camera, frame);
    ASSERT_GT(viewport.mesh_lods().paging.over_budget, 0U);
    ASSERT_GT(viewport.mesh_lods().coarsened_sections, 0U);
    auto reference = frame;
    reference.output = Output::PathReference;
    viewport.set_interactive_world(world, reference);
    FrameOptions clean;
    clean.output = Output::PathReference;
    fresh.set_capture_world(world, {&clean, 1});
    for (unsigned i = 1; i <= 2; ++i) {
        viewport.draw(world.camera, reference);
        fresh.draw(world.camera, clean);
        ASSERT_FALSE(viewport.frame_plan().effective.gpu_geometry);
        EXPECT_EQ(viewport.mesh_lods().paging.pages, 0U);
        EXPECT_EQ(viewport.mesh_lods().paging.pending_sources, 0U);
        EXPECT_EQ(viewport.path_samples(), i);
        EXPECT_EQ(viewport.capture_linear(reference.output).pixels, fresh.capture_linear(clean.output).pixels);
    }
    auto const hit = viewport.trace_shadow_segment({.04F, .03F, -1.F}, {.04F, .03F, 1.F});
    ASSERT_EQ(hit.status, ShadowSegmentStatus::Blocked);
    EXPECT_EQ(hit.entity, 12U);
    EXPECT_EQ(hit.primitive, 17U);
    EXPECT_EQ(hit.source_triangle, 2U * (64 * 128 + 64));
    viewport.set_interactive_world(world, frame);
    viewport.draw(world.camera, frame);
    settle_pages(viewport, world.camera, frame);
    EXPECT_TRUE(viewport.frame_plan().effective.gpu_geometry);
    EXPECT_GT(viewport.mesh_lods().paging.over_budget, 0U);
}

TEST(RendererGeometryComparisonGpu, ShadowOnlySingletonCannotBypassCameraFilter) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto const mesh = test::section(1).mesh;
    ASSERT_LE(mesh->indices.size(), 96U);
    for (unsigned id : {1U, 2U, 3U}) {
        auto& row = world.sections.emplace_back(test::section(id));
        row.mesh = mesh;
        row.readers.camera = id != 1;
        test::set_translation(row, {id == 1 ? 0.F : id == 2 ? -1.F : 1.F, 0, 0});
        row.bounds = test::bounds(row);
    }
    FrameOptions frame;
    frame.technique = Technique::Off;
    frame.capture_guides = true;
    frame.gpu_frustum_culling = false;
    viewer.set_interactive_world(world, frame);
    viewer.draw(world.camera, frame);
    auto const expected = viewer.capture_surface_ids().pixels;
    EXPECT_EQ(std::ranges::count(expected, 1U), 0);
    EXPECT_GT(std::ranges::count(expected, 2U), 0);
    frame.gpu_frustum_culling = true;
    viewer.draw(world.camera, frame);
    auto const completed = viewer.latest_completed_frame();
    ASSERT_TRUE(completed);
    auto const& draws = completed->workload.submissions[static_cast<unsigned>(Stage::DepthPrepass)];
    EXPECT_EQ(draws.direct_fallbacks, 0U);
    EXPECT_EQ(draws.batches, 1U);
    EXPECT_EQ(viewer.capture_surface_ids().pixels, expected);
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, RepeatedOpaqueMeshesShareCommandsAndPreserveRows) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         control(device, test::shader_assets()), grouped(device, test::shader_assets());
    auto             world = test::world();
    world.camera.position = {0, 0, -12};
    auto const first = test::section(1).mesh;
    auto       second = std::make_shared<assets::MeshAsset>(*first);
    for (unsigned i = 0; i < 32; ++i) {
        auto& row = world.sections.emplace_back(test::section(i + 1));
        row.mesh = i % 2 ? second : first;
        row.material.base_color = {float(i) / 32.F, .3F, .9F};
        test::set_scale(row, {i % 3 ? 1.F : -1.F, 1.F, 1.F});
        test::set_translation(row, {(float(i % 8) - 3.5F) * 1.4F, (float(i / 8) - 1.5F) * 1.4F, 0});
        row.bounds = test::bounds(row);
    }
    FrameOptions frame;
    frame.technique = Technique::Off;
    frame.ambient_occlusion = false;
    frame.mesh_page_budget_kib = 1024;
    frame.mesh_cluster_culling = frame.gpu_frustum_culling = frame.capture_guides = true;
    control.resize(width, height);
    grouped.resize(width, height);
    for (int step = 0; step < 2; ++step) {
        auto& moved = world.sections[3];
        moved.transform._42 += .1F;
        moved.bounds = test::bounds(moved);
        frame.gpu_geometry = false;
        control.set_interactive_world(world, frame);
        control.draw(world.camera, frame);
        frame.gpu_geometry = true;
        grouped.set_interactive_world(world, frame);
        grouped.draw(world.camera, frame);
        auto const completed = grouped.latest_completed_frame();
        ASSERT_TRUE(completed);
        EXPECT_EQ(completed->workload.submissions[static_cast<unsigned>(Stage::DepthPrepass)].batches, 2U);
        auto const ids = grouped.capture_surface_ids().pixels;
        EXPECT_EQ(ids, control.capture_surface_ids().pixels);
        for (unsigned id = 1; id <= 32; ++id)
            EXPECT_GT(std::ranges::count(ids, id), 0);
        EXPECT_EQ(grouped.capture_linear().pixels, control.capture_linear().pixels);
        EXPECT_EQ(grouped.capture_linear(Output::MotionVectors).pixels, control.capture_linear(Output::MotionVectors).pixels);
    }

    // Keep both meshes exact but too large for the direct singleton fallback.
    // Publish A alone first so B cannot join its immutable buffer allocation.
    auto const grid_a = test::grid(16);
    auto       grid_b = std::make_shared<assets::MeshAsset>(*grid_a);
    ++grid_b->source_primitive_index;
    ASSERT_GT(grid_a->indices.size(), 96U);
    ASSERT_LT(grid_a->indices.size() / 3, page_min_triangles);
    auto indexed = frame;
    indexed.gpu_geometry = indexed.mesh_cluster_culling = false;
    indexed.mesh_page_budget_kib = 0;
    auto draw_pair = [&] {
        control.set_interactive_world(world, indexed);
        control.draw(world.camera, indexed);
        grouped.set_interactive_world(world, frame);
        grouped.draw(world.camera, frame);
    };
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 12.F;
    world.camera.orthographic_height_m = 8.F;
    world.sections.clear();
    for (unsigned i = 0; i < 32; ++i) {
        auto& row = world.sections.emplace_back(test::section(i + 1));
        row.mesh = i % 2 ? grid_b : grid_a;
        row.primitive = static_cast<unsigned>(row.mesh->source_primitive_index);
        test::set_scale(row, {.0625F, .0625F, .0625F});
        test::set_translation(row, {(float(i % 8) - 3.5F) * 1.5F, 3.F - 2.F * float(i / 8), 0});
        row.bounds = test::bounds(row);
        if (!i) {
            draw_pair();
        }
    }
    auto caster = world.sections.front();
    caster.id = 33;
    caster.readers.camera = false;
    caster.transform._43 = -1.F;
    caster.bounds = test::bounds(caster);
    world.sections.push_back(caster);
    draw_pair();
    auto check_depth = [](Renderer& view, unsigned calls) {
        auto const completed = view.latest_completed_frame();
        ASSERT_TRUE(completed);
        auto const& draws = completed->workload.submissions[static_cast<unsigned>(Stage::DepthPrepass)];
        EXPECT_EQ(draws.direct, 0U);
        EXPECT_EQ(draws.bindings, calls);
        EXPECT_EQ(draws.indirect, calls);
        EXPECT_EQ(draws.candidates, 32U);
    };
    check_depth(control, 32);
    check_depth(grouped, 2);
    EXPECT_EQ(grouped.mesh_lods().paging.routing.small_meshes, 32U);
    EXPECT_EQ(grouped.mesh_lods().paging.routing.fixed_only, 1U);
    auto const hits = grouped.capture_source_hits();
    EXPECT_EQ(hits, control.capture_source_hits());
    for (unsigned i = 0; i < 32; ++i) {
        // Each section is centered in one of eight columns and four rows.
        auto const  x = (i % 8) * width / 8 + width / 16;
        auto const  y = (i / 8) * height / 4 + height / 8;
        auto const& hit = hits.at(y * width + x);
        EXPECT_EQ(hit.entity, i + 1);
        EXPECT_EQ(hit.primitive, world.sections[i].primitive);
        EXPECT_LT(hit.triangle, grid_a->indices.size() / 3);
    }

    // Strict LESS resolves ties within a publication. Which source should
    // win across a change of publication order remains an open choice.
    world.sections.resize(3);
    for (auto& row : world.sections) {
        test::set_translation(row, {row.id == 1 ? 100.F : 0.F, 0, 0});
        row.bounds = test::bounds(row);
    }
    draw_pair();
    constexpr auto center = height / 2 * width + width / 2;
    auto const     source_id = control.capture_source_hits().at(center).entity;
    auto const     grouped_id = grouped.capture_source_hits().at(center).entity;
    EXPECT_TRUE(source_id == 2 || source_id == 3);
    EXPECT_TRUE(grouped_id == 2 || grouped_id == 3);
    std::cout << "Coplanar winner indexed=" << source_id << " grouped=" << grouped_id << '\n';
    device.wait_idle();
}

TEST(RendererGeometryComparisonGpu, CameraPageReplacementPreservesSourceShadow) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             world = textured_grid();
    world.camera.position.z = -24.F;
    world.bounds = world.sections.front().bounds;
    auto& light = world.lights.front();
    light.kind = scene::LightKind::Point;
    light.entity = 40;
    light.position = {-2, 4, -5};
    light.properties.intensity = 120;
    light.properties.range = 25;
    light.properties.shadows = true;
    for (bool indirect : {false, true}) {
        SCOPED_TRACE(indirect);
        Renderer gpu(device, test::shader_assets()), fresh(device, test::shader_assets());
        gpu.resize(width, height);
        fresh.resize(width, height);
        FrameOptions frame;
        frame.technique = Technique::Hard;
        frame.gpu_shadow_culling = indirect;
        frame.ambient_occlusion = false;
        frame.paged_local_shadows = true;
        frame.capture_guides = frame.capture_occlusion_counts = true;
        frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = true;
        frame.static_mesh_lod_error_pixels = .001F;
        frame.mesh_page_budget_kib = 1;
        gpu.set_interactive_world(world, frame);
        gpu.draw(world.camera, frame);
        ASSERT_TRUE(gpu.frame_plan().effective.gpu_geometry);
        ASSERT_TRUE(gpu.frame_plan().executes(Stage::LocalShadows));
        ASSERT_GT(gpu.local_shadow_pages().updated_pages, 0U);
        EXPECT_EQ(gpu.mesh_lods().paging.resident, 0U);
        frame.mesh_page_budget_kib = 16384;
        gpu.draw(world.camera, frame);
        settle_pages(gpu, world.camera, frame);
        ASSERT_GT(gpu.mesh_lods().paging.resident, 1U);
        auto const completed = gpu.latest_completed_frame();
        ASSERT_TRUE(completed);
        EXPECT_EQ(completed->workload.submissions[static_cast<unsigned>(Stage::DepthPrepass)].batches, gpu.mesh_lods().paging.page_rows);
        EXPECT_FALSE(gpu.frame_plan().executes(Stage::LocalShadows));
        EXPECT_EQ(gpu.local_shadow_pages().updated_pages, 0U);
        auto const counts = gpu.capture_culling_counts();
        EXPECT_EQ(std::ranges::count(counts, 1U), 512);
        auto control = frame;
        control.gpu_geometry = control.mesh_cluster_culling = false;
        control.mesh_page_budget_kib = 0;
        control.static_mesh_lod_error_pixels = 0;
        fresh.set_interactive_world(world, control);
        fresh.draw(world.camera, control);
        EXPECT_EQ(gpu.capture_surface_ids().pixels, fresh.capture_surface_ids().pixels);
        EXPECT_EQ(gpu.capture_linear().pixels, fresh.capture_linear().pixels);
        frame.mesh_page_budget_kib = 1;
        gpu.draw(world.camera, frame);
        EXPECT_FALSE(gpu.frame_plan().executes(Stage::LocalShadows));
        test::set_translation(world.sections.front(), {0, 0, .5F});
        world.bounds = world.sections.front().bounds = test::bounds(world.sections.front());
        gpu.set_interactive_world(world, frame);
        gpu.draw(world.camera, frame);
        EXPECT_TRUE(gpu.frame_plan().executes(Stage::LocalShadows));
        test::set_translation(world.sections.front(), {});
        world.bounds = world.sections.front().bounds = test::bounds(world.sections.front());
        device.wait_idle();
    }
}

TEST(RendererGeometryComparisonGpu, IndexedLodClustersAndPages) {
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps) {
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable.";
    }
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(width, height);
    auto const  world = textured_grid();
    auto const& source = world.sections.front().mesh;
    static_cast<void>(test::publish(viewer, world, false));
    auto const& diagnostics_state = device.diagnostics_status();
    std::cout << std::format(
        "geometry {}x{} source_triangles={} source_bytes={} samples={} api_validation={} gpu_validation={} mesh_tier={}\n", width, height,
        source->indices.size() / 3, assets::mesh_geometry_bytes(*source), samples, diagnostics_state.api_validation,
        diagnostics_state.gpu_validation, static_cast<unsigned>(device.capabilities().mesh_shaders));

    platform::LinearImage reference;
    struct Variant {
        char const* name;
        float       error_pixels;
        bool        clusters;
        unsigned    budget_kib;
    };
    constexpr Variant variants[] = {{"indexed", 0, false, 0},
                                    {"clusters", 0, true, 0},
                                    {"lod", 4, false, 0},
                                    {"pages_limited", .005F, false, 64},
                                    {"pages_funded", .005F, false, 4096},
                                    {"pages_relaxed", 128, false, 4096}};
    std::size_t       limited_requests = 0;
    for (auto const& variant : variants) {
        SCOPED_TRACE(variant.name);
        renderer::FrameOptions options;
        options.technique = renderer::Technique::Off;
        options.ambient_occlusion = false;
        options.static_mesh_lod_error_pixels = variant.error_pixels;
        options.mesh_cluster_culling = variant.clusters;
        options.mesh_page_budget_kib = variant.budget_kib;
        viewer.draw(world.camera, options);
        auto const initial = viewer.mesh_lods();
        for (unsigned i = 0; i < 4; ++i) {
            viewer.draw(world.camera, options);
        }
        auto const warm = viewer.latest_completed_frame();
        ASSERT_TRUE(warm);
        Series culling{}, visibility{}, lighting{}, total{};
        for (unsigned i = 0; i < samples; ++i) {
            viewer.draw(world.camera, options);
            auto const frame = viewer.latest_completed_frame();
            ASSERT_TRUE(frame);
            ASSERT_EQ(frame->frame_id, viewer.last_recorded_frame_id());
            ASSERT_EQ(frame->scene_revision, warm->scene_revision);
            ASSERT_EQ(frame->status, diagnostics::Status::Valid);
            ASSERT_EQ(frame->gpu.status, diagnostics::Status::Valid);
            auto const& times = frame->timings;
            ASSERT_TRUE(times.measured(Stage::Culling) && times.measured(Stage::DepthPrepass) && times.measured(Stage::Lighting));
            culling[i] = times.stage(Stage::Culling);
            visibility[i] = times.stage(Stage::DepthPrepass);
            lighting[i] = times.stage(Stage::Lighting);
            total[i] = std::accumulate(times.milliseconds.begin(), times.milliseconds.end(), 0.);
            ASSERT_EQ(viewer.mesh_lods().paging.loads, 0U);
            ASSERT_EQ(viewer.mesh_lods().rendered_triangles, initial.rendered_triangles);
        }
        auto const& effective = viewer.frame_plan().effective;
        ASSERT_TRUE(effective.gpu_frustum_culling && !effective.gpu_occlusion_culling && effective.visibility_buffer());
        ASSERT_EQ(effective.mesh_cluster_culling, variant.clusters);
        ASSERT_EQ(effective.static_mesh_lod_error_pixels, variant.error_pixels);
        ASSERT_EQ(effective.mesh_page_budget_kib, variant.budget_kib);
        auto const memory = device.gpu_memory_snapshot().subsystem(variant.budget_kib ? graphics::MemorySubsystem::MeshPages
                                                                                      : graphics::MemorySubsystem::Geometry);
        auto const counts = viewer.capture_culling_counts();
        auto const kept = std::ranges::count(counts, 1U);
        auto const ids = viewer.capture_surface_ids();
        ASSERT_EQ(ids.pixels.size(), width * height);
        ASSERT_TRUE(std::ranges::all_of(ids.pixels, [](auto id) { return id == 12; }));
        auto const image = viewer.capture_linear();
        if (reference.pixels.empty()) {
            reference = image;
        }
        double const error = relative_rgb_error(image, reference);
        auto const&  status = viewer.mesh_lods();
        auto const&  pages = status.paging;
        auto const   triangles = status.eligible_sections ? status.rendered_triangles : source->indices.size() / 3;
        if (variant.clusters) {
            ASSERT_EQ(counts.size(), status.cluster_instances);
            ASSERT_GT(kept, 0);
            ASSERT_LT(static_cast<std::size_t>(kept), counts.size());
            ASSERT_EQ(triangles, source->indices.size() / 3);
            // Reordering preserves every oriented triangle and its material.
            EXPECT_EQ(error, 0.);
            auto const clustered = assets::build_mesh_clusters(source);
            ASSERT_EQ(clustered.clusters.size(), counts.size());
            std::size_t submitted = 0;
            for (std::size_t i = 0; i < counts.size(); ++i) {
                submitted += counts[i] * clustered.clusters[i].index_count / 3;
            }
            std::cout << std::format("geometry unique_vertices_per_64_triangles indexed={} clustered={} clustered_visible_triangles={}\n",
                                     vertices_per_block(*source), vertices_per_block(*clustered.mesh), submitted);
        } else if (variant.budget_kib) {
            ASSERT_EQ(counts.size(), pages.page_rows);
            ASSERT_GT(kept, 0);
            ASSERT_GT(pages.committed_bytes, 0U);
        } else {
            ASSERT_EQ(counts, std::vector<unsigned>{1U});
        }
        if (variant.budget_kib) {
            ASSERT_GT(pages.pages, 0U);
            ASSERT_GT(pages.fallback_bytes, 0U);
            ASSERT_EQ(pages.requested, pages.resident + pages.over_budget);
            ASSERT_LE(pages.resident_bytes, variant.budget_kib * 1024U);
            if (variant.budget_kib == 64) {
                limited_requests = pages.requested;
                ASSERT_GT(pages.over_budget, 0U);
                ASSERT_GT(pages.resident, 0U);
                ASSERT_GT(status.maximum_error_pixels, variant.error_pixels);
                ASSERT_LT(triangles, source->indices.size() / 3);
            } else {
                ASSERT_EQ(pages.over_budget, 0U);
                ASSERT_LE(status.maximum_error_pixels, variant.error_pixels);
                if (variant.error_pixels < 1) {
                    ASSERT_EQ(pages.requested, limited_requests);
                    ASSERT_GT(initial.paging.loads, 0U);
                } else {
                    ASSERT_LT(pages.requested, limited_requests);
                }
            }
        } else if (variant.error_pixels > 0) {
            ASSERT_EQ(status.coarsened_sections, 1U);
            ASSERT_LT(triangles, source->indices.size() / 3);
            ASSERT_GT(status.maximum_error_pixels, 0.);
            ASSERT_LE(status.maximum_error_pixels, variant.error_pixels);
            ASSERT_GT(status.derived_bytes, 0U);
        }
        std::cout << std::format(
            "geometry {} wave={} triangles={} draws_kept={}/{} derived_bytes={} geometry_committed_bytes={} "
            "threshold_px={} max_error_px={} budget_kib={} pages={} requests={} initial_loads={} resident={} "
            "denied={} resident_bytes={} fallback_index_bytes={} relative_linear_rgb_rmse={:.7f} "
            "median_gpu_ms cull={:.6f} visibility={:.6f} lighting={:.6f} executed_passes={:.6f} range=[{:.6f},{:.6f}]\n",
            variant.name, effective.wave_culling, triangles, kept, counts.size(), status.derived_bytes, memory.allocated_bytes,
            variant.error_pixels, status.maximum_error_pixels, variant.budget_kib, pages.pages, pages.requested, initial.paging.loads,
            pages.resident, pages.over_budget, pages.resident_bytes, pages.fallback_bytes, error, median(culling), median(visibility),
            median(lighting), median(total), std::ranges::min(total), std::ranges::max(total));
    }
    device.wait_idle();
}
// A native height field is a disk in XY. Weld only coincident chart vertices,
// then check the directed triangle boundary independently of hierarchy IDs.
static void check_relief_topology(assets::MeshAsset const& mesh) {
    std::unordered_map<std::uint64_t, unsigned> edges;
    double                                      area = 0;
    for (std::size_t t = 0; t < mesh.indices.size(); t += 3) {
        std::array<unsigned, 3> point{};
        auto const              chart = mesh.vertices.at(mesh.indices[t]).tangent.w;
        for (unsigned j = 0; j < 3; ++j) {
            auto const& v = mesh.vertices.at(mesh.indices[t + j]);
            ASSERT_EQ(chart, v.tangent.w);
            auto const x = unsigned((v.position.x + 8) * 8), y = unsigned((v.position.y + 4) * 16);
            ASSERT_LE(x, 128U);
            ASSERT_LE(y, 128U);
            point[j] = y * 129 + x;
            ASSERT_EQ(v.uv.x, chart > 0 ? 1.5F - float(x) / 128 : float(x) / 128);
        }
        auto const&  a = mesh.vertices.at(mesh.indices[t]).position;
        auto const&  b = mesh.vertices.at(mesh.indices[t + 1]).position;
        auto const&  c = mesh.vertices.at(mesh.indices[t + 2]).position;
        double const twice = (b.y - a.y) * (c.x - a.x) - (b.x - a.x) * (c.y - a.y);
        ASSERT_GT(twice, 0);
        area += twice * .5;
        for (unsigned j = 0; j < 3; ++j) {
            auto           u = point[j], v = point[(j + 1) % 3];
            auto&          bits = edges[(std::uint64_t(std::min(u, v)) << 32) | std::max(u, v)];
            unsigned const bit = u < v ? 1 : 2;
            ASSERT_EQ(bits & bit, 0U);
            bits |= bit;
        }
    }
    ASSERT_EQ(area, 128.);
    for (auto const& [edge, bits] : edges) {
        if (bits == 3)
            continue;
        auto const u = unsigned(edge >> 32), v = unsigned(edge);
        ASSERT_TRUE((u % 129 == v % 129 && (u % 129 == 0 || u % 129 == 128)) || (u / 129 == v / 129 && (u / 129 == 0 || u / 129 == 128)))
            << u << " " << v;
    }
}

TEST(RendererGeometryComparisonGpu, MultipleRootReplay) {
    using namespace renderer;
    using namespace DirectX;
    graphics::Device   device(test::validation());
    Renderer           gpu(device, test::shader_assets()), replay(device, test::shader_assets());
    constexpr unsigned w = 512, h = 256;
    gpu.resize(w, h);
    replay.resize(w, h);
    auto  world = scene::geometry_fixture("geo-seam");
    auto& row = world.sections.front();
    auto  geometry = assets::cook_virtual_geometry(row.mesh);
    auto& groups = geometry.groups;
    // Remove a common super-root to exercise independent stopping points.
    if (std::ranges::count(groups, ~0U, &assets::GeometryGroup::parent) == 1) {
        auto const root = groups.size() - 1;
        auto       forest = std::make_shared<assets::MeshAsset>(*geometry.mesh);
        auto const end = groups.back().first_index;
        forest->indices.clear();
        forest->indices.insert(forest->indices.end(), geometry.mesh->indices.begin(), geometry.mesh->indices.begin() + end);
        geometry.mesh = forest;
        geometry.source_triangles.resize(end / 3);
        groups.pop_back();
        for (auto& group : groups)
            if (group.parent == root)
                group.parent = ~0U;
    }
    ASSERT_GE(std::ranges::count(groups, ~0U, &assets::GeometryGroup::parent), 2);
    ASSERT_NE(groups.front().parent, ~0U);
    auto frame = geometry_fixture_options(Output::VisibilityRow);
    frame.gpu_frustum_culling = frame.capture_occlusion_counts = true;
    auto control = geometry_fixture_options(Output::VisibilityRow);
    control.gpu_frustum_culling = false;
    auto& camera = world.camera;
    camera.projection_kind = scene::CameraProjection::Perspective;
    auto const focal = geometry_focal_pixels(camera, w, h);
    for (bool missing : {false, true}) {
        std::vector<unsigned char> available(groups.size(), 1);
        if (missing)
            available.front() = 0;
        for (float error : {.0001F, 1.F, 64.F}) {
            auto publication = resident_geometry(geometry, focal, error, available);
            row.mesh_clusters = std::make_shared<assets::ClusteredMesh>(std::move(publication.draws));
            row.mesh = row.mesh_clusters->mesh;
            test::publish(gpu, world, false);
            for (float distance : {16.F, 32.F, 16.F}) {
                SCOPED_TRACE(std::format("missing={} error={} distance={}", missing, error, distance));
                camera.position = {0, 0, -distance};
                XMFLOAT4 clip{};
                XMStoreFloat4(&clip, XMMatrixTranspose(camera.view() * camera.projection(float(w) / h)).r[3]);
                auto expected = assets::select_geometry_cut(geometry, clip, focal, error, available);
                gpu.camera_moved();
                gpu.draw(camera, frame);
                auto const counts = gpu.capture_culling_counts();
                ASSERT_EQ(counts.size(), publication.cooked_groups.size());
                auto mesh = std::make_shared<assets::MeshAsset>(*geometry.mesh);
                mesh->indices.clear();
                std::vector<unsigned> selected;
                for (std::size_t i = 0; i < counts.size(); ++i) {
                    if (!counts[i])
                        continue;
                    ASSERT_EQ(counts[i], 1U);
                    auto id = publication.cooked_groups.at(i);
                    selected.push_back(id);
                    auto const& g = groups.at(id);
                    auto        indices = std::span(geometry.mesh->indices).subspan(g.first_index, g.index_count);
                    mesh->indices.insert(mesh->indices.end(), indices.begin(), indices.end());
                }
                std::ranges::sort(selected);
                std::ranges::sort(expected);
                ASSERT_EQ(selected, expected);
                ASSERT_NO_FATAL_FAILURE(check_relief_topology(*mesh));
                auto baked = world;
                baked.sections.front().mesh = mesh;
                baked.sections.front().mesh_clusters.reset();
                replay.set_capture_world(baked, {&control, 1});
                replay.draw(camera, control);
                EXPECT_EQ(gpu.capture_visibility().depth, replay.capture_visibility().depth);
                EXPECT_EQ(gpu.capture_surface_ids().pixels, replay.capture_surface_ids().pixels);
            }
        }
    }
}
TEST(RendererGeometryComparisonGpu, GeometryQualitySweep) {
    using namespace renderer;
    using namespace DirectX;
    graphics::Device   device(test::validation());
    constexpr unsigned w = 854, h = 480;
    struct Pose {
        float x, z, yaw;
    };
    constexpr std::array route{Pose{0, -12, 0}, Pose{0, -12, 0}, Pose{.1F, -12, 0}, Pose{1, -12, 0},  Pose{1, -12, -.15F}, Pose{1, -12, 0},
                               Pose{0, -12, 0}, Pose{0, -3, 0},  Pose{-.2F, -3, 0}, Pose{.2F, -3, 0}, Pose{0, -24, 0},     Pose{0, -12, 0}};
    std::vector<std::uint8_t> rgba(512 * 512 * 4, 255);
    for (unsigned y = 0; y < 512; ++y)
        for (unsigned x = 0; x < 512; ++x) {
            auto* p = rgba.data() + (y * 512 + x) * 4;
            p[0] = std::uint8_t(x / 2);
            p[1] = std::uint8_t(y / 2);
            p[2] = ((x / 8) ^ (y / 8)) & 1 ? 255 : 0;
        }
    auto image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({512, 512, std::move(rgba)})});
    for (auto name : {"geo-relief", "geo-seam"}) {
        auto  world = scene::geometry_fixture(name);
        auto& row = world.sections.front();
        auto  source = std::make_shared<assets::MeshAsset>(*row.mesh);
        source->texcoord_mask = 1;
        row.mesh = source;
        row.material.base_color_texture.image = image;
        row.material.unlit = true;
        row.material.base_color = {1, 1, 1};
        auto& camera = world.camera;
        camera.projection_kind = scene::CameraProjection::Perspective;
        camera.far_distance_m = 64;
        camera.near_distance_m = .1F;
        XMFLOAT4X4 projection{};
        XMStoreFloat4x4(&projection, camera.projection(float(w) / h));
        auto linear = [&](float d) { return (projection._43 - d * projection._44) / (d * projection._34 - projection._33); };
        struct Sample {
            float depth, red, green, blue;
        };
        std::array<std::vector<Sample>, route.size()> truth;
        std::array<std::vector<Sample>, 3>            coarse;
        std::array<std::vector<float>, route.size()>  pinned;
        for (float error : {0.F, .5F, 1.F, 2.F, 4.F, 8.F, 16.F, 25.F, 64.F}) {
            for (bool streaming : {false, true}) {
                SCOPED_TRACE(std::format("{} px={} streaming={}", name, error, streaming));
                Renderer view(device, test::shader_assets());
                view.resize(w, h);
                auto frame = geometry_fixture_options(Output::BaseColor);
                // Only ordinary interactive lighting admits streamed materials.
                // Unlit RGB isolates the texture with every light disabled.
                frame.output = Output::Lighting;
                frame.capture_guides = true;
                frame.gpu_geometry = frame.mesh_cluster_culling = frame.gpu_frustum_culling = error != 0;
                frame.mesh_page_budget_kib = error ? 32768 : 0;
                frame.static_mesh_lod_error_pixels = error;
                frame.material_mip_upload_kib = streaming ? 1 : 0;
                camera.position = {0, 0, -12};
                camera.yaw = 0;
                view.set_interactive_world(world, frame);
                view.draw(camera, frame);
                ASSERT_NO_FATAL_FAILURE(settle_pages(view, camera, frame));
                auto const initial = view.material_mips().resident_mip;
                if (streaming) {
                    ASSERT_GT(view.material_mips().streamed, 0U);
                    ASSERT_GT(initial, 0U);
                }
                for (unsigned step = 0; step < route.size(); ++step) {
                    SCOPED_TRACE(step);
                    auto const pose = route[step];
                    camera.position = {pose.x, 0, pose.z};
                    camera.yaw = pose.yaw;
                    if (step > 1)
                        view.camera_moved();
                    if (streaming && step == 3)
                        frame.material_mip_upload_kib = 2048;
                    view.draw(camera, frame);
                    if (streaming && step == 3) {
                        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                        while (view.material_mips().resident_mip && std::chrono::steady_clock::now() < deadline) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                            view.draw(camera, frame);
                        }
                    }
                    bool const low = streaming && step < coarse.size();
                    ASSERT_EQ(view.material_mips().resident_mip, low ? 3U : 0U);
                    ASSERT_EQ(view.frame_plan().effective.gpu_geometry, error != 0);
                    if (error)
                        ASSERT_GT(view.mesh_lods().paging.pages, 0U);
                    auto const color = view.capture_linear(Output::Lighting);
                    auto const depth = view.capture_linear(Output::Depth);
                    ASSERT_EQ(color.pixels.size(), w * h * 4);
                    ASSERT_EQ(depth.pixels.size(), w * h * 4);
                    auto& ref = low ? coarse[step] : truth[step];
                    if (ref.empty()) {
                        for (std::size_t i = 0; i < depth.pixels.size(); i += 4)
                            ref.push_back({depth.pixels[i], color.pixels[i], color.pixels[i + 1], color.pixels[i + 2]});
                    }
                    if (!streaming)
                        pinned[step].resize(w * h);
                    unsigned changed = 0, common = 0, drift = 0;
                    bool     finite_depth = true;
                    double   dz = 0, rgb = 0;
                    float    peak = 0;
                    for (unsigned i = 0; i < w * h; ++i) {
                        auto const d = depth.pixels[4 * i];
                        finite_depth = finite_depth && std::isfinite(d);
                        if (!streaming)
                            pinned[step][i] = d;
                        else
                            drift += pinned[step][i] != d;
                        auto const& baseline = ref[i];
                        changed += (baseline.depth < 1) != (d < 1);
                        if (d >= 1 || baseline.depth >= 1)
                            continue;
                        ++common;
                        auto const delta = std::abs(linear(d) - linear(baseline.depth));
                        peak = std::max(peak, delta);
                        dz += delta;
                        auto const* c = color.pixels.data() + 4 * i;
                        rgb += std::abs(c[0] - baseline.red) + std::abs(c[1] - baseline.green) + std::abs(c[2] - baseline.blue);
                    }
                    ASSERT_TRUE(finite_depth);
                    ASSERT_GT(common, 0U);
                    ASSERT_TRUE(std::isfinite(dz) && std::isfinite(rgb));
                    if (streaming)
                        EXPECT_EQ(drift, 0U);
                    // Isolate geometry error against exact geometry at the same
                    // mip. A coarse texture alone changes the unlit RGB signal.
                    if (error == 1.F) {
                        EXPECT_EQ(changed, 0U);
                        EXPECT_LE(peak, .003F);
                        EXPECT_LE(rgb / (3 * common), .00015);
                    }
                    if (!streaming && (step == 1 || step == 6 || step == 11))
                        EXPECT_EQ(pinned[step], pinned[0]);
                    std::cout << std::format(
                        "lod_sweep {} px={} stream={} step={} mip={} common={} xor={} mean_mm={:.5f} peak_mm={:.5f} rgb_mae={:.7f} depth_drift={}\n",
                        name, error, streaming, step, view.material_mips().resident_mip, common, changed, dz * 1000 / common, peak * 1000,
                        rgb / (3 * common), drift);
                }
                if (streaming)
                    EXPECT_LT(view.material_mips().resident_mip, initial);
            }
        }
    }
}
} // namespace
