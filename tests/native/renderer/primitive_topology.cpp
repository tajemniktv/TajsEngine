#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/asset_database.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <future>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
constexpr unsigned        width = 65, height = 49;
constexpr scene::EntityId point_id = 0x1234'ABCD'0000'0011ULL, line_id = 0x1234'ABCD'0000'0022ULL;
constexpr scene::EntityId background_id = 0x1234'ABCD'0000'0033ULL, hidden_id = 0x1234'ABCD'0000'0044ULL;

using tajs::test::require;

std::shared_ptr<assets::MeshAsset const> geometry(assets::MeshTopology topology) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->topology = topology;
    mesh->shading = topology == assets::MeshTopology::Triangles ? assets::MeshShading::Surface : assets::MeshShading::Unlit;
    if (topology == assets::MeshTopology::Points) {
        mesh->vertices = {{.position = {-1.5F, 0, 0}, .normal = {0, 1, 0}, .tangent = {1, 0, 0, 1}, .color = {.5F, 1, .25F, 1}}};
        mesh->indices = {0};
        mesh->min = mesh->max = mesh->vertices[0].position;
    } else if (topology == assets::MeshTopology::Lines) {
        mesh->vertices = {{.position = {-2, .8F, 0}, .normal = {0, 1, 0}, .tangent = {1, 0, 0, 1}, .color = {.5F, 1, .25F, 1}},
                          {.position = {2, .8F, 0}, .normal = {0, 1, 0}, .tangent = {1, 0, 0, 1}, .color = {.5F, 1, .25F, 1}}};
        mesh->indices = {0, 1};
        mesh->min = mesh->vertices[0].position;
        mesh->max = mesh->vertices[1].position;
    } else {
        mesh->vertices = {{.position = {-8, -8, 1}, .normal = {0, 0, -1}, .tangent = {1, 0, 0, 1}},
                          {.position = {8, -8, 1}, .normal = {0, 0, -1}, .tangent = {1, 0, 0, 1}},
                          {.position = {8, 8, 1}, .normal = {0, 0, -1}, .tangent = {1, 0, 0, 1}},
                          {.position = {-8, 8, 1}, .normal = {0, 0, -1}, .tangent = {1, 0, 0, 1}}};
        mesh->indices = {0, 2, 1, 0, 3, 2};
        mesh->min = {-8, -8, 1};
        mesh->max = {8, 8, 1};
    }
    // The actual render fixture reopens native v3 geometry rather than retaining
    // the transient importer object.
    auto const welded = assets::weld_mesh_vertices(*mesh);
    require(welded->topology == topology && welded->shading == mesh->shading && welded->indices == mesh->indices,
            "Mesh welding must preserve primitive topology and lighting policy.");
    assets::StaticMeshAsset asset;
    asset.primitives.push_back({.mesh = welded});
    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    assets::write_static_mesh_bulk(stream, asset);
    auto const encoded = stream.str();
    auto const decoded = assets::read_static_mesh_bulk(stream, encoded.size(), 3U);
    require(decoded.size() == 1 && decoded[0]->topology == topology && decoded[0]->shading == mesh->shading &&
                decoded[0]->indices == mesh->indices && decoded[0]->vertices.size() == mesh->vertices.size(),
            "Native mesh roundtrip must preserve true point/line streams and their lighting policy.");
    return decoded.front();
}

void sparse_rays(std::shared_ptr<assets::MeshAsset const> const& triangles) {
    auto const          blas = renderer::build_ray_blas(triangles->vertices, triangles->indices);
    DirectX::XMFLOAT4X4 identity{};
    DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
    std::array<renderer::RayInstanceInput, 3> inputs{{{.local_to_world = identity, .key = 1},
                                                      {.blas = blas, .local_to_world = identity, .key = 2},
                                                      {.local_to_world = identity, .key = 3}}};
    renderer::RayAcceleration                 acceleration;
    acceleration.set_instances(inputs);
    auto const hit = acceleration.trace_nearest({.origin = {0, 0, -6}, .direction = {0, 0, 1}});
    require(acceleration.instances().size() == 3 && hit && hit->instance == 1,
            "Sparse zero-area ray rows must not renumber material or surface-history identities.");
    inputs[1].local_to_world._43 = 2;
    require(acceleration.set_instances(inputs).tlas_refitted, "Sparse triangle transforms must retain the normal TLAS refit path.");
    inputs[1].blas.reset();
    acceleration.set_instances(inputs);
    require(acceleration.instances().size() == 3 && acceleration.tlas_nodes().empty() &&
                !acceleration.trace_nearest({.origin = {0, 0, -6}, .direction = {0, 0, 1}}),
            "Point-only scenes retain source rows without inventing ray-intersectable area.");
}

void verify(graphics::Device& device, std::filesystem::path const& shaders) {
    auto const points = geometry(assets::MeshTopology::Points), lines = geometry(assets::MeshTopology::Lines),
               triangles = geometry(assets::MeshTopology::Triangles);
    sparse_rays(triangles);
    auto               resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer direct(device, shaders, resources), visibility(device, shaders, resources), software(device, shaders, resources);
    std::array         views{&direct, &visibility, &software};
    std::array<renderer::FrameOptions, 3> options{};
    for (auto& option : options) {
        option.capture_guides = true;
        option.ambient_occlusion = false;
        option.gpu_frustum_culling = false;
    }
    for (std::size_t i = 0; i < tajs::test::primary_cases.size(); ++i)
        tajs::test::primary_cases[i].apply(options[i]);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 6.5F;
    world.camera.orthographic_height_m = 4.9F;
    world.camera.far_distance_m = 100;
    auto point = test::section(point_id), line = test::section(line_id), background = test::section(background_id),
         hidden = test::section(hidden_id);
    point.mesh = points;
    line.mesh = lines;
    background.mesh = triangles;
    hidden.mesh = points;
    point.material.base_color = line.material.base_color = {.2F, .1F, .3F};
    point.material.emission = line.material.emission = {.1F, .2F, .05F};
    test::set_translation(hidden, {0, 0, 3});
    world.sections = {point, background, line, hidden};
    std::vector<scene::EntityId> reference_ids;
    for (std::size_t mode = 0; mode < views.size(); ++mode) {
        auto& view = *views[mode];
        view.resize(width, height);
        test::publish(view, world, true);
        view.draw(world.camera, options[mode]);
        auto const& draws = view.lighting_draws();
        if (mode == 0) {
            require(draws.geometry.triangles > 0 && draws.geometry.lines > 0 && draws.geometry.points > 0 && draws.fullscreen_resolves == 0,
                    "The direct lighting control must record native draws for every populated primitive topology.");
        } else if (mode == 1) {
            require(draws.geometry.triangles == 0 && draws.geometry.lines > 0 && draws.geometry.points > 0 &&
                        draws.fullscreen_resolves == 1,
                    "VisBuffer lighting must replace triangle replay while retaining native depth-tested point and line draws.");
        }
        auto const ids = view.capture_surface_ids();
        if (mode == 0)
            reference_ids = ids.pixels;
        else
            require(ids.pixels == reference_ids,
                    "Direct raster, VisBuffer and software primary must agree on point/line coverage and depth.");
        require(std::ranges::count(ids.pixels, point_id) == 1 && std::ranges::count(ids.pixels, line_id) > 25 &&
                    std::ranges::count(ids.pixels, hidden_id) == 0,
                "One-pixel point and line geometry must remain visible while hidden geometry respects triangle depth.");
        auto const image = view.capture_linear();
        for (std::size_t pixel = 0; pixel < ids.pixels.size(); ++pixel)
            if (ids.pixels[pixel] == point_id || ids.pixels[pixel] == line_id) {
                require(std::abs(image.pixels[pixel * 4] - .2F) < .002F && std::abs(image.pixels[pixel * 4 + 1] - .3F) < .002F &&
                            std::abs(image.pixels[pixel * 4 + 2] - .125F) < .002F,
                        "Normal-less point/line shading must add authored emission to vertex-modulated base color.");
            }
    }
    auto predicted = options[1];
    predicted.gpu_frustum_culling = true;
    predicted.gpu_occlusion_culling = true;
    predicted.depth_prediction = renderer::DepthPrediction::Enabled;
    visibility.draw(world.camera, predicted);
    auto camera = world.camera;
    camera.position.x += .25F;
    visibility.draw(camera, predicted);
    require(visibility.frame_plan().effective.depth_prediction == renderer::DepthPrediction::Enabled,
            "Mixed topology must exercise depth prediction with completed history.");
    direct.draw(camera, options[0]);
    require(visibility.capture_surface_ids().pixels == direct.capture_surface_ids().pixels,
            "Recovered triangle depth must preserve point and line coverage after a camera move.");
    for (auto index : {0, 1})
        views[index]->draw(world.camera, options[index]);
    world.sections[0].transform._41 = .2F;
    world.sections[2].transform._41 = .2F;
    for (std::size_t mode = 0; mode < views.size(); ++mode) {
        auto& view = *views[mode];
        test::publish(view, world, true);
        view.draw(world.camera, options[mode]);
        auto const ids = view.capture_surface_ids();
        auto const motion = view.capture_linear(renderer::Output::MotionVectors);
        for (std::size_t pixel = 0; pixel < ids.pixels.size(); ++pixel)
            if (ids.pixels[pixel] == point_id || ids.pixels[pixel] == line_id) {
                require(std::abs(motion.pixels[pixel * 4] + 2.F / width) < .0002F && std::abs(motion.pixels[pixel * 4 + 1]) < .0002F &&
                            motion.pixels[pixel * 4 + 3] > .5F,
                        "Point/line primary guides must publish the same previous camera/object motion as triangles.");
            }
        auto path = options[mode];
        path.output = renderer::Output::PathReference;
        path.reference_samples = 1;
        path.reference_bounces = 1;
        view.draw(world.camera, path);
        require(view.frame_plan().path_uses_surface() && view.frame_plan().shared_surfaces &&
                    view.frame_plan().primary.fallback == renderer::FrameFallback::NonTriangleRasterPrimary,
                "Reference transport must report its raster-primary point/line policy explicitly.");
        auto const path_ids = view.capture_surface_ids();
        require(std::ranges::count(path_ids.pixels, point_id) == 1 && std::ranges::count(path_ids.pixels, line_id) > 25,
                "Path rendering must retain authored point/line visibility.");
    }
    device.wait_idle();
}
} // namespace

TEST(RendererPrimitiveTopologyGpu, Contracts) {
    auto             validation = tajs::test::validation(graphics::ValidationMode::Api);
    graphics::Device device(validation);
    verify(device, tajs::test::shader_assets());
    std::cout << "Native point/line roundtrip, raster coverage, VisBuffer/software primary, sparse rays, material and motion passed.\n";
}

TEST(RendererPrimitiveTopologyGpu, ReusePreparedViewsAndAddTopologiesOnDemand) {
    using State = renderer::PipelinePreparation::State;
    graphics::Device device(test::validation(graphics::ValidationMode::Api));
    auto             worker = std::make_shared<renderer::FramePipelineWorker>();
    auto             resources = std::make_shared<renderer::RenderResources>(device, worker);
    auto const       shaders = test::shader_assets();
    auto             world = test::world();
    world.camera.position = {0, 0, -6};
    world.sections.push_back(test::section(background_id));
    world.sections.back().mesh = geometry(assets::MeshTopology::Triangles);
    renderer::FrameOptions options;
    options.gpu_frustum_culling = false;
    // Triangle-only VisBuffer needs a consumer to prepare the depth pyramid before lines arrive.
    options.capture_occlusion_counts = true;
    options.gpu_shadow_culling = options.gpu_occlusion_culling = options.eye_adaptation = true;

    renderer::Renderer editor(device, shaders, resources);
    editor.resize(width, height);
    test::publish(editor, world, true);
    editor.draw(world.camera, options);
    ASSERT_TRUE(editor.frame_plan().executes(renderer::Stage::DepthPyramid));
    ASSERT_TRUE(editor.frame_plan().executes(renderer::Stage::ShadowCulling));
    ASSERT_TRUE(editor.frame_plan().executes(renderer::Stage::EyeAdaptation));
    auto const reference = editor.capture_surface_ids().pixels;
    ASSERT_GT(std::ranges::count(reference, background_id), 0);

    // Block new jobs so readiness proves reuse, independent of driver speed.
    std::promise<void> release;
    worker->enqueue({}, [blocked = release.get_future()] { blocked.wait(); });
    renderer::Renderer play(device, shaders, resources);
    play.resize(width, height);
    test::publish(play, world, true);
    ASSERT_EQ(play.poll_pipelines(world.camera, options).state, State::Ready);
    play.draw(world.camera, options);
    EXPECT_EQ(play.capture_surface_ids().pixels, reference);

    world.sections.push_back(test::section(line_id));
    world.sections.back().mesh = geometry(assets::MeshTopology::Lines);
    test::publish(play, world, true);
    EXPECT_EQ(play.poll_pipelines(world.camera, options).state, State::Pending);
    release.set_value();
    play.draw(world.camera, options);
    EXPECT_GT(std::ranges::count(play.capture_surface_ids().pixels, line_id), 0);

    test::publish(editor, world, true);
    EXPECT_EQ(editor.poll_pipelines(world.camera, options).state, State::Ready);
    editor.draw(world.camera, options);
    EXPECT_EQ(editor.capture_surface_ids().pixels, play.capture_surface_ids().pixels);
}
