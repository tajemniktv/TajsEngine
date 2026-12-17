#include "tests/support/environment.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/renderer/shadows/directional_cascades.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace DirectX;
using namespace tajs;

using tajs::test::require;

void coverage(float scale, float aspect) {
    scene::Camera camera{.position = {4 * scale, 3 * scale, -7 * scale},
                         .yaw = 0.42F,
                         .pitch = -0.18F,
                         .near_distance_m = 0.05F * scale,
                         .far_distance_m = 250 * scale};
    scene::Bounds bounds{.min = {-50 * scale, -10 * scale, -60 * scale}, .max = {45 * scale, 70 * scale, 75 * scale}};
    auto const    plan = renderer::plan_directional_cascades(camera, aspect, bounds, {0.4F, 0.8F, -0.2F});
    auto const    inverse_view = XMMatrixInverse(nullptr, camera.view());
    auto const    slope = std::tan(XMConvertToRadians(camera.vertical_fov_degrees) * 0.5F);
    float         previous = camera.near_distance_m;
    for (auto const& cascade : plan) {
        require(cascade.distances.x == previous && cascade.distances.y > previous, "Cascade splits must cover the full camera range.");
        require(cascade.distances.z > 0 && cascade.distances.w > 0, "Cascade metric data must stay positive.");
        auto const matrix = XMLoadFloat4x4(&cascade.view_projection);
        for (float distance : {cascade.distances.x, cascade.distances.y}) {
            for (float x : {-1.0F, 1.0F}) {
                for (float y : {-1.0F, 1.0F}) {
                    auto const point = XMVectorSet(x * slope * distance * aspect, y * slope * distance, distance, 1);
                    XMFLOAT3   clip{};
                    XMStoreFloat3(&clip, XMVector3TransformCoord(XMVector3TransformCoord(point, inverse_view), matrix));
                    require(std::abs(clip.x) < 1.001F && std::abs(clip.y) < 1.001F && clip.z >= -0.001F && clip.z <= 1.001F,
                            "Every camera-slice corner must remain inside its cascade, including the snapped guard band.");
                }
            }
        }
        for (unsigned corner = 0; corner < 8; ++corner) {
            auto const  point = XMVectorSet((corner & 1U) ? bounds.max.x : bounds.min.x, (corner & 2U) ? bounds.max.y : bounds.min.y,
                                            (corner & 4U) ? bounds.max.z : bounds.min.z, 1);
            float const depth = XMVectorGetZ(XMVector3TransformCoord(point, matrix));
            require(depth >= -0.001F && depth <= 1.001F, "Off-camera casters must not be clipped from the light's depth range.");
        }
        previous = cascade.distances.y;
    }
    require(previous == camera.far_distance_m, "The final cascade must reach the far plane.");
}

void stability_and_rejection() {
    scene::Camera       camera{.position = {0, 2, 0}};
    scene::Bounds const bounds{.min = {-1000, -1000, -1000}, .max = {1000, 1000, 1000}};
    auto const          first = renderer::plan_directional_cascades(camera, 1.5F, bounds, {0, 1, 0});
    camera.position.x += first[0].distances.z * 0.05F;
    auto const moved = renderer::plan_directional_cascades(camera, 1.5F, bounds, {0, 1, 0});
    require(std::memcmp(&first[0].view_projection, &moved[0].view_projection, sizeof(XMFLOAT4X4)) == 0,
            "Sub-texel camera movement must retain the snapped shadow projection.");
    bool rejected = false;
    try {
        static_cast<void>(renderer::plan_directional_cascades(camera, 1.5F, bounds, {}));
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "A zero light direction must fail before producing nonfinite GPU matrices.");
    camera.far_distance_m = camera.near_distance_m;
    rejected = false;
    try {
        static_cast<void>(renderer::plan_directional_cascades(camera, 1.5F, bounds, {0, 1, 0}));
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, "An empty camera clip interval must be rejected.");
}
}

TEST(RendererDirectionalCascades, ReusesOnlyFullyCoveredCameraSlices) {
    using namespace tajs;
    scene::Camera       camera{.position = {0, 2, 0}};
    scene::Bounds const bounds{.min = {-1000, -1000, -1000}, .max = {1000, 1000, 1000}};
    auto const          plan = [&] { return renderer::plan_directional_cascades(camera, 1.5F, bounds, {0, 1, 0}); };
    auto const          cached = plan();
    camera.yaw += .01F;
    auto turned = plan();
    for (unsigned i = 0; i < turned.size(); ++i) {
        auto const forward = turned[i].view.x;
        ASSERT_TRUE(renderer::retain_directional_coverage(turned, i, cached[i], camera, 1.5F));
        EXPECT_EQ(turned[i].view.x, forward);
        EXPECT_NE(forward, cached[i].view.x);
        EXPECT_EQ(std::memcmp(&turned[i].view_projection, &cached[i].view_projection, sizeof(turned[i].view_projection)), 0);
    }
    camera.position.x += 500.F;
    auto outside = plan();
    EXPECT_FALSE(renderer::retain_directional_coverage(outside, 0, cached[0], camera, 1.5F));
    camera.position.x = 0.F;
    camera.vertical_fov_degrees = 20.F;
    auto zoomed = plan();
    EXPECT_FALSE(renderer::retain_directional_coverage(zoomed, 0, cached[0], camera, 1.5F));
}

TEST(RendererDirectionalCascades, Contracts) {
    for (float scale : {0.001F, 1.0F, 1000.0F}) {
        for (float aspect : {0.5F, 1.0F, 2.4F}) {
            coverage(scale, aspect);
        }
    }
    stability_and_rejection();
}

TEST(RendererDirectionalCascades, ReceiverKeysScrollAndRejectIncompleteDepth) {
    using namespace renderer;
    scene::Camera camera{.position = {0, 0, -6}};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 6;
    camera.orthographic_height_m = 4;
    camera.far_distance_m = 50;
    scene::Bounds const               bounds{{-8, -4, -4}, {8, 4, 4}};
    scene::EvaluatedStaticMeshSection receiver;
    receiver.bounds = {{-6, -2, -.1F}, {6, 2, .1F}};
    DirectionalPages pages;
    XMFLOAT3         light{0, 0, -1};
    auto const       prepare = [&](bool complete = true, unsigned allowance = 2) {
        pages.prepare(camera, 1.5F, bounds, light, std::span(&receiver, 1), complete, allowance);
        return pages.stats;
    };
    auto first = prepare();
    ASSERT_EQ(first.requested, 4U);
    EXPECT_EQ(first.redrawn, 2U);
    EXPECT_EQ(first.pending, 2U);
    // Dropping a prepared batch publishes none of its proposed keys.
    EXPECT_EQ(prepare().invalid, 4U);
    pages.finish();
    EXPECT_EQ(prepare().invalid, 2U);
    pages.finish();
    auto const warm = prepare();
    EXPECT_EQ(warm.ready, 4U);
    EXPECT_EQ(warm.redrawn, 0U);
    camera.position.x += 2.F;
    auto const scroll = prepare();
    EXPECT_EQ(scroll.ready, 4U);
    EXPECT_EQ(scroll.redrawn, 2U);
    pages.finish();
    scene::Bounds const old_caster{{.4F, .4F, -3}, {.6F, .6F, -2}};
    scene::Bounds const new_caster{{2.4F, .4F, -3}, {2.6F, .6F, -2}};
    std::array const    moved{old_caster, new_caster};
    pages.invalidate(moved);
    auto const interrupted = prepare(true, 0);
    EXPECT_EQ(interrupted.invalid, 2U);
    EXPECT_EQ(interrupted.ready, 2U);
    EXPECT_EQ(interrupted.pending, 0U);
    EXPECT_EQ(prepare().redrawn, 2U);
    pages.finish();
    light = {.2F, 0, -1};
    auto const rotated = prepare();
    EXPECT_EQ(rotated.invalid, rotated.requested);
    pages.finish();
    EXPECT_EQ(prepare(false).ready, 0U);
    auto const restored = prepare();
    EXPECT_EQ(restored.invalid, restored.requested);
    light = {0, 0, -1};
    camera.position.x = 0;
    receiver.bounds = {{.3F, .3F, -.1F}, {.6F, .6F, .1F}};
    auto const sparse = prepare();
    EXPECT_EQ(sparse.considered, 4U);
    EXPECT_EQ(sparse.rejected, 3U);
    EXPECT_EQ(sparse.requested, 1U);
    receiver.bounds = {{8, .3F, -.1F}, {9, .6F, .1F}};
    EXPECT_EQ(prepare().requested, 0U);
}

TEST(RendererDirectionalCascadesGpu, FinePagesRecoverSubtexelOffCameraShadow) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(320, 120);
    auto world = test::world();
    world.environment.strength = 0;
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = 4;
    world.camera.orthographic_height_m = 1.5F;
    // A long orthographic slice makes the standard cascade too coarse to
    // resolve a narrow blocker. The receiver is still near the camera.
    world.camera.far_distance_m = 200;
    world.lights.front().properties.direction = {-1, 0, -1};
    world.lights.front().properties.shadows = true;
    auto wall = test::section(1);
    wall.casts_shadows = false;
    test::set_scale(wall, {6, 4, .1F});
    auto caster = test::section(2);
    test::set_translation(caster, {-3, 0, -3.05F});
    test::set_scale(caster, {.022F, 1.F, .006F});
    world.sections = {wall, caster};
    test::publish(viewer, world, true);
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    viewer.draw(world.camera, frame);
    auto const ray = viewer.capture_linear();
    frame.technique = Technique::Hard;
    viewer.draw(world.camera, frame);
    auto const coarse = viewer.capture_linear();
    frame.directional_shadow_pages = true;
    auto const growth_limit = device.optional_growth_limit();
    device.set_optional_growth_limit(0);
    viewer.draw(world.camera, frame);
    EXPECT_FALSE(viewer.frame_plan().directional_pages.admitted);
    EXPECT_TRUE(viewer.frame_plan().requested.directional_shadow_pages);
    EXPECT_FALSE(viewer.frame_plan().effective.directional_shadow_pages);
    EXPECT_TRUE(viewer.frame_plan().capabilities.directional_pages_supported);
    EXPECT_FALSE(viewer.frame_plan().availability.directional_pages_supported);
    EXPECT_TRUE(std::ranges::contains(viewer.frame_plan().fallback_reasons(), FrameFallback::DirectionalPagesUnavailable));
    EXPECT_EQ(viewer.frame_plan().directional_pages.pending, 0U);
    EXPECT_EQ(viewer.capture_linear().pixels, coarse.pixels);
    device.set_optional_growth_limit(growth_limit);
    viewer.draw(world.camera, frame);
    auto const first = viewer.frame_plan().directional_pages;
    auto const memory = device.video_memory_budget();
    if (!first.admitted && memory && memory->budget_bytes && memory->usage_bytes + 20U * 1024U * 1024U > memory->budget_bytes) {
        GTEST_SKIP() << "Not enough video memory to qualify the expanded directional depth array.";
    }
    ASSERT_TRUE(first.admitted);
    EXPECT_TRUE(viewer.frame_plan().effective.directional_shadow_pages);
    EXPECT_FALSE(std::ranges::contains(viewer.frame_plan().fallback_reasons(), FrameFallback::DirectionalPagesUnavailable));
    ASSERT_TRUE(first.complete_depth);
    ASSERT_EQ(first.requested, 4U);
    EXPECT_EQ(first.redrawn, 2U);
    EXPECT_EQ(first.bytes, 4U * 1024U * 1024U);
    auto const partial = viewer.capture_linear();
    viewer.draw(world.camera, frame);
    auto const fine = viewer.capture_linear();
    auto const repair_timing = viewer.timings();
    ASSERT_EQ(viewer.frame_plan().directional_pages.ready, 4U);
    auto const revision = viewer.frame_plan().directional_pages.coverage_revision;
    viewer.draw(world.camera, frame);
    EXPECT_FALSE(viewer.frame_plan().executes(Stage::Shadow));
    EXPECT_EQ(viewer.frame_plan().directional_pages.redrawn, 0U);
    EXPECT_EQ(viewer.frame_plan().directional_pages.coverage_revision, revision);
    EXPECT_EQ(viewer.capture_linear().pixels, fine.pixels);
    double   coarse_error = 0, fine_error = 0;
    unsigned improved = 0, retained = 0;
    for (std::size_t offset = 0; offset < fine.pixels.size(); offset += 4) {
        auto const a = coarse.pixels[offset], b = fine.pixels[offset], reference = ray.pixels[offset];
        ASSERT_TRUE(std::isfinite(a) && std::isfinite(b) && std::isfinite(reference));
        coarse_error += std::abs(a - reference);
        fine_error += std::abs(b - reference);
        if (std::abs(a - reference) > std::abs(b - reference)) {
            ++improved;
            retained += partial.pixels[offset] == a;
        }
    }
    EXPECT_GT(improved, 20U);
    EXPECT_GT(retained, 0U) << "Unwritten pages must retain current cascade coverage";
    EXPECT_LT(fine_error, coarse_error);

    // The occluder spans the horizontal page seam. PCSS blocker search and
    // filtering must see matching depth from both guard bands.
    frame.technique = Technique::ContactHardening;
    viewer.draw(world.camera, frame);
    auto const soft = viewer.capture_linear();
    ASSERT_EQ(soft.width, 320U);
    ASSERT_EQ(soft.height, 120U);
    for (unsigned x = 0; x < soft.width; ++x) {
        auto const row = soft.height / 2;
        auto const a = soft.pixels[((row - 1) * soft.width + x) * 4];
        auto const b = soft.pixels[(row * soft.width + x) * 4];
        EXPECT_NEAR(a, b, 1.e-4F * std::max(1.F, std::abs(a)));
    }
    frame.technique = Technique::Hard;

    // Move the offscreen caster without changing the depth interval. Cancel
    // the first repair and require a new update on the next recording.
    test::set_translation(world.sections.back(), {-2.6F, 0, -3.05F});
    test::publish(viewer, world, true);
    viewer.prepare(world.camera, frame);
    static_cast<void>(device.begin());
    viewer.record(world.camera, frame);
    auto const repair = viewer.frame_plan().directional_pages;
    device.cancel_recording();
    EXPECT_GT(repair.invalid, 0U);
    viewer.draw(world.camera, frame);
    EXPECT_EQ(viewer.frame_plan().directional_pages.invalid, 4U);
    viewer.draw(world.camera, frame);
    EXPECT_NE(viewer.frame_plan().directional_pages.coverage_revision, revision);
    EXPECT_NE(viewer.capture_linear().pixels, fine.pixels);
    std::cout << "Directional pages requested=" << first.requested << " ready=" << first.ready << " bytes=" << first.bytes
              << " cascade_error=" << coarse_error << " fine_error=" << fine_error << " improved_pixels=" << improved
              << " partial_coarse_pixels=" << retained
              << " refine_shadow_ms=" << (repair_timing.measured(Stage::Shadow) ? repair_timing.stage(Stage::Shadow) : -1.) << '\n';
}
