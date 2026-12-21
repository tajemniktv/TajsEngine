#include "tests/support/primary_cases.h"
#include "engine/scene/geometry_fixture.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include <set>
#include "tests/support/graphics.h"
#include "tests/support/posed_chart.h"
#include "tests/support/render_fixture.h"
#include "engine/renderer/visibility/visibility_geometry.h"
#include "engine/renderer/visibility/indirect_draws.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
constexpr unsigned        width = 65U, height = 49U;
constexpr scene::EntityId moving_id = 0x1234'ABCD'8765'0001ULL, static_id = 0x1234'ABCD'8765'0002ULL;
constexpr std::size_t     center = static_cast<std::size_t>(height / 2U) * width + width / 2U;

using tajs::test::require;

std::shared_ptr<assets::MeshAsset const> sheet() {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->vertices = {{.position = {-2, -2, 0}, .normal = {0, 0, -1}, .uv = {0, 0}},
                      {.position = {2, -2, 0}, .normal = {0, 0, -1}, .uv = {1, 0}},
                      {.position = {2, 2, 0}, .normal = {0, 0, -1}, .uv = {1, 1}},
                      {.position = {-2, 2, 0}, .normal = {0, 0, -1}, .uv = {0, 1}}};
    mesh->indices = {0, 2, 1, 0, 3, 2};
    mesh->min = {-2, -2, 0};
    mesh->max = {2, 2, 0};
    mesh->texcoord_mask = 1U;
    return mesh;
}

std::shared_ptr<assets::MeshAsset const> pose(std::shared_ptr<assets::MeshAsset const> const& rest,
                                              std::shared_ptr<assets::MeshAsset const> const& previous, float offset, float shear) {
    auto mesh = std::make_shared<assets::MeshAsset>(*rest);
    mesh->deformation_active = true;
    mesh->previous_pose_valid = previous != nullptr;
    mesh->previous_pose_source = previous;
    for (auto& vertex : mesh->vertices) {
        vertex.position.x += offset + shear * vertex.position.y;
    }
    if (previous) {
        for (auto const& vertex : previous->vertices) {
            mesh->previous_positions.push_back(vertex.position);
        }
    }
    mesh->min.x = -2.0F + offset - 2.0F * std::abs(shear);
    mesh->max.x = 2.0F + offset + 2.0F * std::abs(shear);
    return mesh;
}

void packed_previous_positions(std::shared_ptr<assets::MeshAsset const> const& source) {
    std::array const                   sources{source, source};
    renderer::PackedVisibilityGeometry atlas(sources);
    std::array<std::uint32_t, 6U>      header{};
    std::memcpy(header.data(), atlas.bytes().data() + atlas.offset(*source), sizeof(header));
    require(header[5] == sizeof(DirectX::XMFLOAT3) && std::memcmp(atlas.bytes().data() + header[4], source->previous_positions.data(),
                                                                  source->previous_positions.size() * sizeof(DirectX::XMFLOAT3)) == 0,
            "Visibility history must retain exact parallel previous-pose positions independently of current geometry.");
    auto const blas = renderer::build_ray_blas(source->vertices, source->indices, source->previous_positions);
    for (auto const& triangle : blas->triangles()) {
        auto const       corners = std::span(source->indices).subspan(static_cast<std::size_t>(triangle.source_triangle) * 3U, 3U);
        std::array const previous{triangle.previous_a, triangle.previous_b, triangle.previous_c};
        for (unsigned i = 0U; i < 3U; ++i) {
            require(std::memcmp(&previous[i], &source->previous_positions[corners[i]], sizeof(DirectX::XMFLOAT3)) == 0,
                    "BVH leaf reordering must preserve the previous positions of the original indexed triangle.");
        }
    }
}

void check_motion(renderer::Renderer& view, float x, float y, bool valid) {
    auto const ids = view.capture_surface_ids();
    auto const motion = view.capture_linear(renderer::Output::MotionVectors);
    require(ids.pixels[center] == moving_id, "The motion oracle must sample the intended deformed entity.");
    auto const* pixel = motion.pixels.data() + center * 4U;
    require(std::isfinite(pixel[0]) && std::isfinite(pixel[1]) && std::abs(pixel[0] - x) < .00015F && std::abs(pixel[1] - y) < .00015F &&
                (pixel[3] > .5F) == valid,
            "Deformed motion must use the exact previous mesh-local point and this view's previous instance transform.");
    unsigned static_pixels = 0U;
    for (std::size_t i = 0U; i < ids.pixels.size(); ++i) {
        if (ids.pixels[i] == static_id) {
            ++static_pixels;
            require(std::abs(motion.pixels[i * 4U]) < .00015F && std::abs(motion.pixels[i * 4U + 1U]) < .00015F,
                    "Static meshes sharing a draw list with deformed meshes must keep their native position alias and zero velocity.");
        }
    }
    require(static_pixels != 0U, "The fixture must exercise both static and previous-pose input stream strides.");
}

void verify_shared_atlases(graphics::Device& device, std::filesystem::path const& shader_assets) {
    auto               resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer unified(device, shader_assets, resources);
    renderer::Renderer split(device, shader_assets, resources, renderer::RendererLifetime::WaitForIdle,
                             scene::RayGeometryMode::SplitDeformations);
    auto               world = test::world();
    auto               rest = sheet();
    world.sections = {test::section(moving_id), test::section(static_id)};
    auto& moving = world.sections.front();
    moving.material.double_sided = true;
    moving.authored_outward_normals = false;
    moving.mesh = pose(rest, nullptr, .25F, .3F);
    test::set_translation(world.sections.back(), {4.F, 0, 0});

    // The combined generation covers both objects, but borrowing it as the
    // split view's static atlas would keep the animated pose alive indefinitely.
    EXPECT_TRUE(test::publish(unified, world, true).ray_static_atlas_uploaded);
    auto const first = test::publish(split, world, true);
    EXPECT_TRUE(first.ray_static_atlas_uploaded);
    EXPECT_TRUE(first.ray_deformed_atlas_uploaded);

    moving.mesh = pose(rest, moving.mesh, .5F, .1F);
    EXPECT_TRUE(test::publish(unified, world, true).ray_static_atlas_uploaded);
    auto const second = test::publish(split, world, true);
    EXPECT_FALSE(second.ray_static_atlas_uploaded);
    EXPECT_TRUE(second.ray_deformed_atlas_uploaded);
    EXPECT_EQ(second.ray_blas_refits, 1U);
    for (auto* view : {&unified, &split}) {
        EXPECT_EQ(view->trace_shadow_segment({0, 0, -6}, {0, 0, 6}).status, renderer::ShadowSegmentStatus::Blocked);
        EXPECT_EQ(view->trace_shadow_segment({4, 0, -6}, {4, 0, 6}).status, renderer::ShadowSegmentStatus::Blocked);
    }
}

void verify_motion(graphics::Device& device, std::filesystem::path const& shader_assets, scene::RayGeometryMode mode,
                   bool split_attributes = false, bool gpu_binary = false) {
    auto                          resources = std::make_shared<renderer::RenderResources>(device);
    constexpr auto                lifetime = renderer::RendererLifetime::WaitForIdle;
    scene::RayBuildSettings const build{.split_triangles = split_attributes, .gpu_binary = gpu_binary};
    renderer::Renderer            visibility(device, shader_assets, resources, lifetime, mode, build),
        software(device, shader_assets, resources, lifetime, mode, build);
    std::array                                                           views{&visibility, &software};
    std::array<renderer::FrameOptions, tajs::test::primary_cases.size()> options{};
    for (auto& frame : options) {
        frame.output = renderer::Output::MotionVectors;
        frame.ambient_occlusion = false;
        frame.gpu_frustum_culling = false;
        frame.ray_geometry_mode = mode;
        frame.ray_build = build;
    }
    for (std::size_t i = 0; i < tajs::test::primary_cases.size(); ++i)
        tajs::test::primary_cases[i].apply(options[i]);
    for (auto* view : views) {
        view->resize(width, height);
    }
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto rest = sheet();
    auto moving = test::section(moving_id);
    moving.mesh = rest;
    moving.authored_outward_normals = false;
    auto stationary = test::section(static_id);
    test::set_scale(stationary, {.5F, .5F, .5F});
    test::set_translation(stationary, {3.1F, 0, 0});
    world.sections = {moving, stationary};
    auto publish = [&](renderer::Renderer& view) { return test::publish(view, world, true); };
    for (std::size_t i = 0U; i < views.size(); ++i) {
        static_cast<void>(publish(*views[i]));
        views[i]->draw(world.camera, options[i]);
        check_motion(*views[i], 0, 0, false);
    }
    auto first = pose(rest, rest, .25F, .3F);
    packed_previous_positions(first);
    world.sections.front().mesh = first;
    test::set_translation(world.sections.front(), {.2F, .1F, 0});
    // At the center ray the current local point is (-.2,-.1,0). Inverting
    // x_current=x_rest+.25+.3*y_rest gives prior (-.42,-.1,0).
    float const y_scale = 1.0F / std::tan(scene::Camera::default_vertical_fov_degrees * std::numbers::pi_v<float> / 360.0F);
    float const x_scale = y_scale * static_cast<float>(height) / width;
    bool const  split = mode == scene::RayGeometryMode::SplitDeformations;
    for (std::size_t i = 0U; i < views.size(); ++i) {
        auto const update = publish(*views[i]);
        EXPECT_EQ(update.ray_blas_refits, i == 0U && mode != scene::RayGeometryMode::Rebuild ? 1U : 0U);
        EXPECT_EQ(update.ray_blas_builds, i == 0U && mode == scene::RayGeometryMode::Rebuild ? 1U : 0U);
        EXPECT_EQ(update.ray_deformed_atlas_uploaded, split && i == 0U);
        EXPECT_EQ(update.ray_static_atlas_uploaded, !split && i == 0U);
        EXPECT_EQ(update.ray_deformed_triangles, split ? 2U : 0U);
        // A split atlas retains the two original meshes (including the rest
        // pose). Only the first animated publication has to create a pose atlas.
        EXPECT_EQ(update.ray_gpu_meshes, gpu_binary ? (split ? 3U : 2U) : 0U);
        EXPECT_EQ(update.ray_gpu_fallback_meshes, 0U);
        EXPECT_EQ(update.ray_gpu_refit_meshes, gpu_binary && !split && i == 0U ? 1U : 0U);
        EXPECT_EQ(update.ray_tlas_refitted, mode != scene::RayGeometryMode::Rebuild);
        views[i]->draw(world.camera, options[i]);
        if (views[i] == &visibility) {
            auto const& upload = visibility.mesh_lods().paging.visibility;
            EXPECT_GT(upload.resident_views, 0U);
            EXPECT_EQ(upload.payload_bytes, 0U);
            EXPECT_EQ(upload.header_bytes, 2U * sizeof(renderer::PackedVisibilityGeometry::Stream));
        }
        EXPECT_EQ(views[i]->frame_plan().effective.ray_build.split_triangles, split_attributes);
        EXPECT_EQ(views[i]->frame_plan().effective.ray_geometry_mode, mode);
        check_motion(*views[i], -.42F * x_scale / 12.0F, .1F * y_scale / 12.0F, true);
        views[i]->draw(world.camera, options[i]);
        check_motion(*views[i], 0, 0, true);
    }

    // Two publications between rendered frames must not use the later pose's
    // immediate predecessor as if this view had actually rendered it.
    auto const initial_streams = resources->find_mesh(*first);
    ASSERT_TRUE(initial_streams);
    auto second = pose(rest, first, .35F, .2F);
    world.sections.front().mesh = second;
    for (std::size_t i = 0U; i < views.size(); ++i) {
        auto const update = publish(*views[i]);
        auto const next_streams = resources->find_mesh(*second);
        ASSERT_TRUE(next_streams);
        EXPECT_EQ(initial_streams->indices.Get(), next_streams->indices.Get());
        EXPECT_NE(initial_streams->vertices.Get(), next_streams->vertices.Get());
        EXPECT_NE(initial_streams->previous_vertices.Get(), next_streams->previous_vertices.Get());
        EXPECT_EQ(update.ray_gpu_refit_meshes, gpu_binary && i == 0U ? 1U : 0U);
        EXPECT_EQ(update.ray_deformed_atlas_uploaded, split && i == 0U);
        EXPECT_EQ(update.ray_static_atlas_uploaded, !split && i == 0U);
    }
    auto third = pose(rest, second, .45F, .1F);
    world.sections.front().mesh = third;
    for (std::size_t i = 0U; i < views.size(); ++i) {
        static_cast<void>(publish(*views[i]));
        views[i]->draw(world.camera, options[i]);
        check_motion(*views[i], 0, 0, false);
        views[i]->draw(world.camera, options[i]);
        check_motion(*views[i], 0, 0, true);
    }

    // Seeking to an unrelated animation frame preserves topology but supplies
    // no predecessor. Neither primary may infer motion from the old pose.
    world.sections.front().mesh = pose(rest, nullptr, -.4F, -.2F);
    for (std::size_t i = 0U; i < views.size(); ++i) {
        static_cast<void>(publish(*views[i]));
        views[i]->draw(world.camera, options[i]);
        check_motion(*views[i], 0, 0, false);
        views[i]->draw(world.camera, options[i]);
        check_motion(*views[i], 0, 0, true);
        views[i]->reset_surface_history();
        views[i]->draw(world.camera, options[i]);
        check_motion(*views[i], 0, 0, false);
    }

    // Drop the static atlas entirely and resolve vertex alpha from the animated
    // attributes. A material-only edit must reuse both geometry buffers.
    world.sections.resize(1);
    auto cutout = std::make_shared<assets::MeshAsset>(*third);
    for (auto& vertex : cutout->vertices) {
        vertex.color.w = .25F;
    }
    auto& surface = world.sections.front();
    surface.mesh = cutout;
    surface.material.double_sided = true;
    surface.material.alpha_cutoff = .5F;
    static_cast<void>(publish(software));
    software.draw(world.camera, options[1]);
    EXPECT_EQ(software.capture_surface_ids().pixels[center], 0U);
    EXPECT_EQ(software.trace_shadow_segment({0, 0, -6}, {0, 0, 6}).status, renderer::ShadowSegmentStatus::Clear);
    surface.material.alpha_cutoff = .1F;
    EXPECT_FALSE(publish(software).ray_blas_uploaded);
    software.draw(world.camera, options[1]);
    EXPECT_EQ(software.capture_surface_ids().pixels[center], moving_id);
    EXPECT_EQ(software.trace_shadow_segment({0, 0, -6}, {0, 0, 6}).status, renderer::ShadowSegmentStatus::Blocked);
}
} // namespace

TEST(RendererDeformationMotionGpu, ResidentMorphStreams) {
    using namespace renderer;
    graphics::Device device(test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    Renderer         current(device, test::shader_assets(), resources), held(device, test::shader_assets(), resources);
    current.resize(width, height);
    held.resize(width, height);
    auto frame = geometry_fixture_options(Output::MotionVectors);
    auto verify = [&](RenderMesh const& mesh, bool exact = true) {
        auto const&    source = *mesh.source;
        auto&          output = *mesh.vertices.Get();
        auto const     bytes = output.GetDesc().Width;
        auto           readback = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        auto&          list = device.begin();
        constexpr auto state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        graphics::Device::transition(list, output, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list.CopyBufferRegion(readback.Get(), 0, &output, 0, bytes);
        graphics::Device::transition(list, output, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
        device.submit(true);
        auto       vertices = std::as_bytes(std::span(source.vertices));
        auto       positions = std::as_bytes(std::span(source.previous_positions));
        auto const bounds_offset = vertices.size() + source.vertices.size() * sizeof(DirectX::XMFLOAT3);
        ASSERT_EQ(mesh.morph_bounds_address(), output.GetGPUVirtualAddress() + bounds_offset);
        ASSERT_GE(bytes, bounds_offset + 2 * sizeof(DirectX::XMFLOAT3));
        void* data = nullptr;
        graphics::check(readback->Map(0, nullptr, &data), "Read back morph output");
        auto compare = [&](std::span<std::byte const> reference, std::size_t offset) {
            auto const* gpu = static_cast<std::byte const*>(data) + offset;
            for (std::size_t i = 0; i < reference.size(); i += sizeof(float)) {
                float actual, expected;
                std::memcpy(&actual, gpu + i, sizeof(float));
                std::memcpy(&expected, reference.data() + i, sizeof(float));
                if (exact)
                    EXPECT_EQ(actual, expected) << "byte " << offset + i;
                else
                    EXPECT_NEAR(actual, expected, .00001F) << "byte " << offset + i;
            }
        };
        compare(vertices, 0);
        std::array const bounds{source.min, source.max};
        compare(std::as_bytes(std::span(bounds)), bounds_offset);
        if (source.previous_pose_valid)
            compare(positions, vertices.size());
        D3D12_RANGE no_write{};
        readback->Unmap(0, &no_write);
    };
    for (auto const name : {"geo-morph", "geo-skin", "geo-deform"}) {
        SCOPED_TRACE(name);
        auto world = scene::geometry_fixture(name);
        held.set_interactive_world(world, frame);
        held.draw(world.camera, frame);
        auto const initial = held.capture_geometry_trace();
        ASSERT_EQ(initial.rows.size(), 1U);
        ASSERT_NE(initial.rows.front().source_hash, 0U);
        auto previous = initial.rows.front().pose_hash;
        auto first = resources->find_mesh(*world.sections.front().mesh);
        ASSERT_TRUE(first);
        ASSERT_TRUE(first->morph_streams);
        verify(*first);
        std::set<D3D12_GPU_VIRTUAL_ADDRESS> slots;
        for (unsigned step : {16U, 32U, 48U, 64U, 80U, 96U}) {
            SCOPED_TRACE(step);
            scene::pose_geometry_fixture(world, step);
            current.set_interactive_world(world, frame);
            current.draw(world.camera, frame);
            auto const trace = current.capture_geometry_trace();
            ASSERT_EQ(trace.rows.size(), 1U);
            EXPECT_EQ(trace.rows.front().source_hash, initial.rows.front().source_hash);
            EXPECT_EQ(trace.rows.front().transform_hash, initial.rows.front().transform_hash);
            // The triangular animation crosses the bind pose twice per cycle.
            EXPECT_EQ(trace.rows.front().pose_hash == initial.rows.front().pose_hash, step % (scene::geometry_pose_period / 2) == 0);
            EXPECT_EQ(trace.rows.front().previous_positions_hash, previous);
            previous = trace.rows.front().pose_hash;
            auto mesh = resources->find_mesh(*world.sections.front().mesh);
            ASSERT_TRUE(mesh);
            ASSERT_EQ(mesh->morph_streams, first->morph_streams);
            EXPECT_EQ(mesh->indices.Get(), first->indices.Get());
            EXPECT_NE(mesh->vertices.Get(), first->vertices.Get());
            slots.insert(mesh->vertex_view.BufferLocation);
            verify(*mesh);
        }
        EXPECT_EQ(slots.size(), 2U);
        verify(*first);
        auto edited = std::make_shared<assets::MeshAsset>(*world.sections.front().mesh);
        edited->vertices.front().color.x = .25F;
        world.sections.front().mesh = edited;
        current.set_interactive_world(world, frame);
        auto cpu = resources->find_mesh(*edited);
        ASSERT_TRUE(cpu);
        EXPECT_FALSE(cpu->morph_streams);
        EXPECT_EQ(cpu->morph_bounds_address(), 0U);
    }
    // Exercise two independent morph weights, a vertex blend and an
    // orientation-reversing transform with different prior/current palettes.
    auto world = scene::geometry_fixture("geo-deform");
    auto bind = std::make_shared<assets::MeshAsset>(*world.sections.front().mesh->morph_pose->bind);
    // 65 workgroups force the last reduction lane to visit a second box.
    // The final partial group contributes extrema missed by a floor dispatch.
    auto const seed = bind->vertices.front();
    bind->vertices.resize(4097, seed);
    bind->vertices.back().position = {2.F, 3.F, -4.F};
    bind->morph_targets.front().positions.resize(bind->vertices.size());
    bind->morph_targets.front().positions.back() = {.25F, -.5F, .5F};
    bind->morph_targets.emplace_back().positions.assign(bind->vertices.size(), {0, .25F, .5F});
    bind->skin_vertices.assign(bind->vertices.size(), {0, 2});
    bind->skin_influences = {{0, .25F}, {1, .75F}};
    assets::validate_mesh_deformation(*bind);
    std::shared_ptr<assets::MeshAsset const> prior;
    for (float amplitude : {.5F, -.75F, 1.F}) {
        using namespace DirectX;
        std::array<float, 2>      weights{amplitude, 1.F - amplitude};
        std::array<XMFLOAT4X4, 2> joints;
        XMStoreFloat4x4(&joints[0], XMMatrixTranslation(amplitude, 0, 0));
        XMStoreFloat4x4(&joints[1], XMMatrixScaling(-2.F, 1.F, .5F) * XMMatrixRotationY(amplitude) * XMMatrixTranslation(0, amplitude, 0));
        auto evaluated = std::make_shared<assets::MeshAsset>(assets::deform_mesh(*bind, weights, joints, prior.get()));
        evaluated->previous_pose_source = prior;
        assets::record_morph_pose(evaluated, bind, weights, joints);
        auto& row = world.sections.front();
        row.mesh = evaluated;
        world.bounds = row.bounds = test::bounds(row);
        current.set_interactive_world(world, frame);
        auto mesh = resources->find_mesh(*evaluated);
        ASSERT_TRUE(mesh);
        ASSERT_TRUE(mesh->morph_streams);
        verify(*mesh, false);
        std::array<CullingBounds, 3> rows{};
        rows[1].casts_shadows = 7U;
        rows[1].shadow_error_m = .375F;
        auto initial = device.upload(std::as_bytes(std::span(rows)));
        auto target =
            graphics::create_buffer(device.native(), sizeof(rows), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                    L"Pose bounds test", graphics::MemorySubsystem::Geometry, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto result = graphics::create_buffer(device.native(), sizeof(rows), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        XMFLOAT4X4 transform;
        auto const matrix = XMMatrixScaling(2, -.25F, .5F) * XMMatrixRotationY(.5F) * XMMatrixTranslation(-5, 3, 7);
        XMStoreFloat4x4(&transform, matrix);
        auto& list = device.begin();
        graphics::Device::transition(list, *target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        list.CopyBufferRegion(target.Get(), 0, initial.Get(), 0, sizeof(rows));
        graphics::Device::transition(list, *target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        resources->record_morph_bounds(list, *mesh, transform, *target.Get(), 1);
        graphics::Device::transition(list, *target.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list.CopyBufferRegion(result.Get(), 0, target.Get(), 0, sizeof(rows));
        device.submit(true);
        void* mapped = nullptr;
        graphics::check(result->Map(0, nullptr, &mapped), "Read transformed morph bounds");
        auto actual = rows;
        std::memcpy(actual.data(), mapped, sizeof(rows));
        D3D12_RANGE no_write{};
        result->Unmap(0, &no_write);
        EXPECT_EQ(std::memcmp(&actual[0], &rows[0], sizeof(CullingBounds)), 0);
        EXPECT_EQ(std::memcmp(&actual[2], &rows[2], sizeof(CullingBounds)), 0);
        EXPECT_EQ(actual[1].casts_shadows, rows[1].casts_shadows);
        EXPECT_EQ(actual[1].shadow_error_m, rows[1].shadow_error_m);
        auto const expected = scene::mesh_bounds(*evaluated, matrix);
        for (unsigned axis = 0; axis < 3; ++axis) {
            EXPECT_NEAR(XMVectorGetByIndex(XMLoadFloat3(&actual[1].min), axis), XMVectorGetByIndex(XMLoadFloat3(&expected.min), axis),
                        .00002F);
            EXPECT_NEAR(XMVectorGetByIndex(XMLoadFloat3(&actual[1].max), axis), XMVectorGetByIndex(XMLoadFloat3(&expected.max), axis),
                        .00002F);
        }
        prior = evaluated;
    }
    device.wait_idle();
}

TEST(RendererDeformationMotionGpu, SharedAtlasKinds) {
    graphics::Device device(test::validation());
    verify_shared_atlases(device, test::shader_assets());
    device.wait_idle();
}

TEST(RendererDeformationMotionGpu, PosedChartPlaybackAndSeek) {
    namespace chart = test::chart;
    test::TestDirectory temp;
    chart::Fixture      fixture(temp.path());
    auto const          quarter = fixture.evaluate(.25F);
    auto const          half = fixture.advance(.25F);
    auto const          skipped = fixture.advance(.25F);
    auto const          seek = fixture.evaluate(.5F);
    ASSERT_EQ(half.sections.at(0).mesh->previous_pose_source.lock(), quarter.sections.at(0).mesh);
    ASSERT_EQ(skipped.sections.at(0).mesh->previous_pose_source.lock(), half.sections.at(0).mesh);
    EXPECT_FALSE(seek.sections.at(0).mesh->previous_pose_valid);

    // From the authored linear morph and joint translation, X speeds at
    // A,B,C,D are .5, 1.75, 1, -.25 m/s. At t=.5 the ABC weights (2,4,2)/8
    // give x=36/32 and 1.25 m/s. ACD (1,13,2)/16 gives x=33/32 and .8125 m/s.
    // Motion points back .25 seconds, with 32 pixels per metre.
    graphics::Device device(test::validation());
    for (auto provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        renderer::Renderer view(device, test::shader_assets());
        view.resize(chart::width, chart::height);
        auto frame = renderer::geometry_fixture_options(renderer::Output::MotionVectors);
        provider.apply(frame);
        auto const publish = [&](scene::RenderWorldSnapshot const& world) {
            view.set_interactive_world(world, frame);
            view.draw(world.camera, frame);
            ASSERT_TRUE(provider.matches(view.frame_plan()));
        };
        auto const check = [&](bool valid, float abc, float acd) {
            auto const ids = view.capture_surface_ids();
            auto const motion = view.capture_linear(renderer::Output::MotionVectors);
            auto const probe = [&](int x32, int y32, float dx) {
                auto const i = static_cast<std::size_t>((chart::height / 2 - y32) * chart::width + chart::width / 2 + x32);
                EXPECT_EQ(ids.pixels.at(i), fixture.entity);
                EXPECT_EQ(motion.pixels.at(4 * i + 3) > .5F, valid);
                EXPECT_NEAR(motion.pixels.at(4 * i) * chart::width, dx, .01F);
                EXPECT_NEAR(motion.pixels.at(4 * i + 1) * chart::height, 0.F, .01F);
            };
            probe(36, -16, abc);
            probe(33, 28, acd);
        };
        ASSERT_NO_FATAL_FAILURE(publish(quarter));
        ASSERT_NO_FATAL_FAILURE(publish(half));
        check(true, -10.F, -6.5F);
        view.draw(half.camera, frame);
        check(true, 0.F, 0.F);
        // The view never drew the three-quarter pose. Seeking back to
        // the same coordinates still breaks pose correspondence.
        ASSERT_NO_FATAL_FAILURE(publish(seek));
        check(false, 0.F, 0.F);
    }
}

TEST(RendererDeformationMotionGpu, PosedChartGroupedFrustumCulling) {
    using namespace renderer;
    namespace chart = test::chart;
    constexpr unsigned  placements = 256;
    constexpr float     chart_offset = -5.F, distant_offset = -13.F;
    test::TestDirectory temp;
    chart::Fixture      fixture(temp.path());
    graphics::Device    device(test::validation());
    Renderer            view(device, test::shader_assets());
    view.resize(chart::width, chart::height);
    auto frame = geometry_fixture_options(Output::SurfaceId);
    test::visibility_buffer.apply(frame);
    frame.gpu_frustum_culling = true;
    frame.mesh_page_budget_kib = 32768;

    auto probe = chart::posed.front();
    probe.x32 += static_cast<int>(chart_offset * 32.F);
    auto const draw = [&](scene::RenderWorldSnapshot const& world, bool visible) {
        view.draw(world.camera, frame);
        auto const& plan = view.frame_plan();
        ASSERT_TRUE(test::visibility_buffer.matches(plan));
        ASSERT_TRUE(plan.executes(Stage::Culling));
        // All placements share one draw command and one spatial parent.
        EXPECT_EQ(view.capture_culling_counts(), std::vector<unsigned>{visible ? 1U : 0U});
        EXPECT_EQ(view.capture_surface_ids().pixels.at(probe.pixel()), visible ? fixture.entity : 0U);
    };
    auto const move_x = [](scene::EvaluatedStaticMeshSection& row, float delta) {
        row.transform._41 += delta;
        row.bounds.min.x += delta;
        row.bounds.max.x += delta;
    };
    auto const check_bounds = [](scene::Bounds const& box, scene::Bounds expected) {
        EXPECT_FLOAT_EQ(box.min.x, expected.min.x);
        EXPECT_FLOAT_EQ(box.min.y, expected.min.y);
        EXPECT_FLOAT_EQ(box.min.z, expected.min.z);
        EXPECT_FLOAT_EQ(box.max.x, expected.max.x);
        EXPECT_FLOAT_EQ(box.max.y, expected.max.y);
        EXPECT_FLOAT_EQ(box.max.z, expected.max.z);
    };

    for (float seconds : {0.F, 1.F, 0.F}) {
        SCOPED_TRACE(seconds);
        bool const posed = seconds == 1.F;
        auto       world = fixture.evaluate(seconds);
        ASSERT_EQ(world.sections.size(), 1U);
        ASSERT_EQ(world.sections.front().id, fixture.entity);
        auto distant = world.sections.front();
        move_x(distant, distant_offset);
        move_x(world.sections.front(), chart_offset);
        for (unsigned i = 1; i < placements; ++i) {
            distant.id = 0x8749'2BC3'0000'0000ULL + i;
            ASSERT_NE(distant.id, fixture.entity);
            world.sections.push_back(distant);
        }
        world.bounds = {distant.bounds.min, world.sections.front().bounds.max};

        std::vector<CullingBounds> boxes;
        boxes.reserve(placements);
        for (auto const& row : world.sections) {
            boxes.push_back({row.bounds.min, row.bounds.max, 1U});
        }
        std::array<CullingBatch, 1> batches{{{.first = 0, .count = placements, .index_count = 6}}};
        auto                        grouped = IndirectDrawLayout::prepare(batches, {{0, placements, 6, 0, 0}}, boxes.size(), placements);
        grouped.append_parents(boxes);
        ASSERT_EQ(grouped.blocks.size(), 1U);
        auto const root = grouped.blocks.front().parent_bounds;
        ASSERT_EQ(root, placements);
        auto const& parent = boxes.at(root);
        // The bind extrema are (-1,-1,0) and (1,1,0). The authored skin and
        // morph give posed extrema (-1.25,-1,-.5) and (2.75,1,.5).
        // The camera's left edge is -225/64 m, between the two max X values.
        scene::Bounds const expected =
            posed ? scene::Bounds{{-14.25F, -1.F, -.5F}, {-2.25F, 1.F, .5F}} : scene::Bounds{{-14.F, -1.F, 0.F}, {-4.F, 1.F, 0.F}};
        check_bounds({parent.min, parent.max}, expected);

        world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{0}});
        {
            SCOPED_TRACE("Initial pose publication");
            view.set_interactive_world(world, frame);
            ASSERT_NO_FATAL_FAILURE(draw(world, posed));
        }

        if (posed) {
            // Publish a fresh layout with all placements outside the frustum.
            // A patch of the near leaf must then refresh both the block and
            // its spatial children, or they still reject the whole range.
            {
                SCOPED_TRACE("Offscreen posed group");
                world.animation_layout = std::make_shared<scene::AnimationLayout const>(scene::AnimationLayout{{0}});
                move_x(world.sections.front(), distant_offset - chart_offset);
                world.bounds.max = distant.bounds.max;
                auto const hidden = view.set_interactive_world(world, frame);
                EXPECT_EQ(hidden.culling_patch_bytes, 0U);
                ASSERT_NO_FATAL_FAILURE(draw(world, false));
            }

            SCOPED_TRACE("Incremental placement update");
            move_x(world.sections.front(), chart_offset - distant_offset);
            world.bounds.max = world.sections.front().bounds.max;
            auto const restored = view.set_interactive_world(world, frame);
            EXPECT_EQ(restored.mesh_uploads, 0U);
            EXPECT_GT(restored.culling_patch_bytes, sizeof(CullingBounds));
            ASSERT_NO_FATAL_FAILURE(draw(world, true));
        }
    }
    device.wait_idle();
}

TEST(RendererDeformationMotionGpu, GpuNodeBuildAndRefit) {
    graphics::Device device(test::validation());
    verify_motion(device, test::shader_assets(), scene::RayGeometryMode::Refit, false, true);
    verify_motion(device, test::shader_assets(), scene::RayGeometryMode::SplitDeformations, true, true);
    device.wait_idle();
}

TEST(RendererDeformationMotionGpu, Contracts) {
    graphics::Device device(tajs::test::validation());
    verify_motion(device, tajs::test::shader_assets(), scene::RayGeometryMode::Rebuild);
    verify_motion(device, tajs::test::shader_assets(), scene::RayGeometryMode::Refit);
    verify_motion(device, tajs::test::shader_assets(), scene::RayGeometryMode::SplitDeformations);
    verify_motion(device, tajs::test::shader_assets(), scene::RayGeometryMode::Refit, true);
    verify_motion(device, tajs::test::shader_assets(), scene::RayGeometryMode::SplitDeformations, true);
    device.wait_idle();
    std::cout << "Visibility buffer and software-primary deformation motion, paused poses and skipped-view invalidation passed.\n";
}
