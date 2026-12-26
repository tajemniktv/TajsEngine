#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include "engine/graphics/resources/resource.h"
#include "engine/renderer/geometry/particle_instances.h"
#include "engine/renderer/geometry/render_resources.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using namespace std::chrono_literals;
constexpr scene::EntityId owner = 0xa97b'0065'0000'01d3ULL;

// Explicit qualification only. No readback is used to prepare a draw.
template <class T> std::vector<T> capture_rows(graphics::Device& device, ID3D12Resource& buffer, D3D12_RESOURCE_STATES state) {
    auto const bytes = buffer.GetDesc().Width;
    auto       readback = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto&      list = device.begin();
    graphics::Device::transition(list, buffer, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0, &buffer, 0, bytes);
    graphics::Device::transition(list, buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
    device.submit(true);
    std::vector<T> rows(bytes / sizeof(T));
    void*          data = nullptr;
    graphics::check(readback->Map(0, nullptr, &data), "Read diagnostic particle rows");
    std::memcpy(rows.data(), data, rows.size() * sizeof(T));
    constexpr D3D12_RANGE no_write{};
    readback->Unmap(0, &no_write);
    return rows;
}

void compare(DirectX::XMFLOAT3 actual, DirectX::XMFLOAT3 expected) {
    EXPECT_NEAR(actual.x, expected.x, 3e-5F);
    EXPECT_NEAR(actual.y, expected.y, 3e-5F);
    EXPECT_NEAR(actual.z, expected.z, 3e-5F);
}

TEST(RendererParticleInstancesGpu, GeneratedBoundsAndSpawnHistory) {
    using namespace DirectX;
    graphics::Device                device(test::validation());
    ParticleInstanceBuilder         builder(device, test::shader_assets());
    scene::ParticleEmitterComponent emitter{
        .seed = 713U, .rate = 128U, .prewarm = false, .lifetime_s = 1.F, .radius_m = .3F, .width_m = 8.F};
    auto const   transform = XMMatrixScaling(-2, .5F, 1) * XMMatrixTranslation(2, 1, -3);
    InstanceData prototype{};
    prototype.axes = {XMFLOAT3{-2, 0, 0}, XMFLOAT3{0, .5F, 0}, XMFLOAT3{0, 0, 1}};
    prototype.normal_axes = {XMFLOAT3{-.5F, 0, 0}, XMFLOAT3{0, 2, 0}, XMFLOAT3{0, 0, 1}};
    prototype.origin = {2, 1, -3};
    prototype.source_row_orientation = 0x80000000U;
    prototype.color_opacity = {1, .5F, .25F, .75F};
    std::shared_ptr<ParticleInstances const>       previous;
    std::vector<scene::EvaluatedStaticMeshSection> prior;
    for (auto time : {0ms, 505ms, 1055ms, 1090ms, 3000ms, 33554435000ms, 33554430000ms}) {
        auto batch = scene::particle_batch(owner, emitter, transform, time);
        batch.prototype.casts_shadows = time != 1055ms;
        auto const             control = scene::evaluate_particles(batch);
        auto const             input = std::make_shared<scene::ParticleBatch const>(batch);
        ParticleInstanceStatus status;
        auto const             generation = builder.generate(input, prototype, status);
        ASSERT_TRUE(status.generated);
        EXPECT_EQ(status.async_compute, device.capabilities().enhanced_barriers);
        EXPECT_EQ(bool(generation->compute_fence), status.async_compute);
        EXPECT_EQ(generation->dependency_enqueued, status.async_compute);
        ASSERT_EQ(status.count, control.size());
        EXPECT_EQ(builder.generate(input, prototype, status), generation);
        EXPECT_FALSE(status.generated);
        EXPECT_EQ(status.uploaded_bytes, 0U);
        auto  history = graphics::create_buffer(device.native(), batch.count * sizeof(GpuSurfaceInstance), D3D12_HEAP_TYPE_DEFAULT,
                                                D3D12_RESOURCE_STATE_COMMON, L"Particle history control", graphics::MemorySubsystem::Scene,
                                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto& list = device.begin();
        constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        graphics::Device::transition(list, *history.Get(), D3D12_RESOURCE_STATE_COMMON, write);
        builder.history(generation, previous, *history.Get(), 1234U);
        graphics::Device::transition(list, *history.Get(), write, read);
        device.submit(true);
        auto const rows =
            capture_rows<InstanceData>(device, *generation->instances.Get(),
                                       read | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        auto const bounds = capture_rows<CullingBounds>(device, *generation->bounds.Get(), read);
        auto const records = capture_rows<GpuSurfaceInstance>(device, *history.Get(), read);
        ASSERT_EQ(rows.size(), control.size());
        ASSERT_EQ(bounds.size(), control.size());
        ASSERT_EQ(records.size(), control.size());
        for (unsigned index = 0; index < batch.count; ++index) {
            auto const& expected = control[index];
            auto const& matrix = expected.transform;
            auto const& row = rows[index];
            compare(row.origin, {matrix._41, matrix._42, matrix._43});
            compare(row.axes[0], {matrix._11, matrix._12, matrix._13});
            compare(row.axes[1], {matrix._21, matrix._22, matrix._23});
            compare(row.axes[2], {matrix._31, matrix._32, matrix._33});
            EXPECT_NEAR(row.normal_axes[0].x, 1.F / matrix._11, 3e-5F);
            EXPECT_EQ(row.color_opacity.w, prototype.color_opacity.w);
            EXPECT_EQ(row.source_row_orientation, 0x80000000U | index);
            compare(bounds[index].min, expected.bounds.min);
            compare(bounds[index].max, expected.bounds.max);
            EXPECT_EQ(bounds[index].casts_shadows, unsigned(expected.casts_shadows));
            auto const& record = records[index];
            EXPECT_EQ(record.geometry_offset, 1234U);
            EXPECT_EQ(record.ray_source, ~0U);
            EXPECT_EQ((std::uint64_t(record.entity_id[1]) << 32U) | record.entity_id[0], owner);
            auto const found = std::ranges::find(prior, expected.primitive, &scene::EvaluatedStaticMeshSection::primitive);
            // Same low ordinal bits after 2^32 spawns cannot restore history.
            bool const valid = found != prior.end() && time != 33554435000ms;
            EXPECT_EQ(record.has_previous, unsigned(valid));
            auto const& old = valid ? found->transform : matrix;
            auto const& actual = record.previous_transform;
            compare({actual._41, actual._42, actual._43}, {old._41, old._42, old._43});
            EXPECT_FLOAT_EQ(actual._44, 1.F);
        }
        previous = generation;
        prior = control;
    }
}

TEST(RendererParticleInstancesGpu, ViewsShadowsAndExactFallback) {
    using namespace DirectX;
    graphics::Device device(test::validation());
    auto const       shaders = test::shader_assets();
    auto             shared = std::make_shared<RenderResources>(device);
    Renderer         first(device, shaders, shared), second(device, shaders, shared), control(device, shaders);
    for (auto* view : {&first, &second, &control})
        view->resize(128, 96);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.vertical_fov_degrees = 35.F;
    world.lights.clear();
    scene::EvaluatedLight light;
    light.entity = 40;
    light.position = {-1, 0, -12};
    light.properties.intensity = 350;
    light.properties.shadows = true;
    light.properties.range = 0;
    world.lights.push_back(light);
    auto camera = world.camera;
    camera.position.x = 40.F;
    scene::ParticleEmitterComponent emitter{
        .seed = 41U, .rate = 128U, .prewarm = false, .lifetime_s = 1.F, .radius_m = .32F, .width_m = 8.F};
    FrameOptions frame{.technique = Technique::Filtered, .ambient_occlusion = false};
    for (auto time : {0ms, 500ms, 1050ms, 1200ms}) {
        auto batch = scene::particle_batch(owner, emitter, XMMatrixIdentity(), time);
        batch.prototype.mesh = assets::primitive_mesh(assets::PrimitiveKind::Box);
        batch.prototype.casts_shadows = time != 1200ms;
        world.particle_batch = std::make_shared<scene::ParticleBatch const>(batch);
        auto exact = world;
        scene::materialize_particles(exact);
        // Keep shadow matrices on the same fit for the CPU control.
        exact.bounds = scene::particle_bounds(batch);
        using Clock = std::chrono::steady_clock;
        auto const start = Clock::now();
        first.set_world(world, false);
        second.set_world(world, false);
        auto const submit = std::chrono::duration<double, std::micro>(Clock::now() - start);
        control.set_world(exact, false);
        auto const first_status = first.particle_instances();
        ASSERT_EQ(first_status.route, ParticleRoute::Gpu);
        EXPECT_FALSE(first_status.exact_cpu_placements());
        EXPECT_TRUE(first_status.generated);
        EXPECT_FALSE(second.particle_instances().generated);
        EXPECT_EQ(first_status.async_compute, device.capabilities().enhanced_barriers);
        EXPECT_EQ(second.particle_instances().async_compute, first_status.async_compute);
        EXPECT_EQ(second.particle_instances().uploaded_bytes, 0U);
        EXPECT_EQ(first.trace_shadow_segment({0, 0, -2}, {0, 0, 2}).status, ShadowSegmentStatus::Unavailable);
        first.draw(world.camera, frame, FrameExecution::Queued);
        second.draw(camera, frame, FrameExecution::Queued);
        control.draw(world.camera, frame);
        auto const visible = first.capture_culling_counts();
        EXPECT_EQ(visible, control.capture_culling_counts());
        ASSERT_EQ(visible.size(), 1U);
        EXPECT_EQ(second.capture_culling_counts(), std::vector<unsigned>{0U});
        auto const shadow = first.capture_shadow_culling_counts();
        EXPECT_EQ(shadow, control.capture_shadow_culling_counts());
        auto const distant = second.capture_shadow_culling_counts();
        ASSERT_GE(distant.size(), 6U);
        unsigned kept = 0;
        for (auto const& counts : std::span(distant).last(6)) {
            ASSERT_EQ(counts.size(), 1U);
            kept += counts.front();
        }
        EXPECT_EQ(kept != 0, batch.prototype.casts_shadows);
        auto const ids = first.capture_surface_ids();
        EXPECT_TRUE(ids.pixels == control.capture_surface_ids().pixels);
        auto const far_ids = second.capture_surface_ids();
        EXPECT_FALSE(std::ranges::contains(far_ids.pixels, owner));
        if (time >= 500ms) {
            EXPECT_TRUE(std::ranges::contains(ids.pixels, owner));
            EXPECT_LT(visible.front(), batch.count);
            EXPECT_GT(visible.front(), 0U);
        }
        auto const status = first.particle_instances();
        std::cout << "GPU particle batch count=" << status.count << " rejected=" << status.count - visible.front()
                  << " async_compute=" << status.async_compute << " CPU_publish_two_views_us=" << submit.count()
                  << " gpu_generation_ms=" << status.generation_ms.value_or(-1) << " placement_upload_B=" << status.uploaded_bytes
                  << " instance_and_bounds_B=" << status.storage_bytes << " light_rows=" << kept << '\n';
    }

    auto exact = scene::evaluate_particles(*world.particle_batch);
    std::ranges::sort(exact, {}, &scene::EvaluatedStaticMeshSection::primitive);
    ASSERT_EQ(exact.size(), world.particle_batch->count);
    first.set_world(world, true);
    EXPECT_EQ(first.particle_instances().route, ParticleRoute::CpuExact);
    auto const rows = first.ray_mesh_layouts();
    ASSERT_EQ(rows.size(), 1U);
    ASSERT_EQ(rows.front().owners.size(), exact.size());
    for (unsigned i = 0; i < exact.size(); ++i) {
        EXPECT_EQ(rows.front().owners[i].entity, exact[i].id);
        EXPECT_EQ(rows.front().owners[i].primitive, exact[i].primitive);
    }
    second.draw(world.camera, {.output = Output::Normals, .primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay});
    EXPECT_EQ(second.particle_instances().route, ParticleRoute::CpuExact);

    auto layer = *world.particle_batch;
    layer.prototype.material.alpha_blend = true;
    world.particle_batch = std::make_shared<scene::ParticleBatch const>(layer);
    first.set_world(world, false);
    EXPECT_EQ(first.particle_instances().route, ParticleRoute::CpuLayer);
    layer.prototype.material.alpha_blend = false;
    world.particle_batch = std::make_shared<scene::ParticleBatch const>(layer);
    device.set_optional_resources_enabled(false);
    first.set_world(world, false);
    EXPECT_EQ(first.particle_instances().route, ParticleRoute::CpuBudget);
    world.sections.push_back(test::section(99));
    test::publish(first, world, false);
    EXPECT_EQ(first.particle_instances().route, ParticleRoute::CpuMixed);
}
TEST(RendererParticleInstancesGpu, SharedCurrentKeepsViewLocalMotion) {
    using namespace DirectX;
    graphics::Device device(test::validation());
    auto             shared = std::make_shared<RenderResources>(device);
    auto const       shaders = test::shader_assets();
    Renderer         first(device, shaders, shared), second(device, shaders, shared);
    first.resize(128U, 96U);
    second.resize(128U, 96U);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    scene::ParticleEmitterComponent emitter{.rate = 1U,
                                            .prewarm = false,
                                            .radius_m = 2.F,
                                            .width_m = 0.F,
                                            .wind_x_mps = 1.F,
                                            .scatter_mps = 0.F,
                                            .rise_mps = 0.F,
                                            .gravity_mps2 = 0.F};
    auto                            at = [&](auto time) {
        auto batch = scene::particle_batch(owner, emitter, XMMatrixIdentity(), time);
        batch.prototype.mesh = assets::primitive_mesh(assets::PrimitiveKind::Box);
        return std::make_shared<scene::ParticleBatch const>(batch);
    };
    FrameOptions frame{.output = Output::MotionVectors};
    world.particle_batch = at(0ms);
    first.set_world(world, false);
    first.draw(world.camera, frame, FrameExecution::Queued);
    world.particle_batch = at(250ms);
    second.set_world(world, false);
    second.draw(world.camera, frame, FrameExecution::Queued);
    world.particle_batch = at(500ms);
    first.set_world(world, false);
    second.set_world(world, false);
    ASSERT_TRUE(first.particle_instances().generated);
    ASSERT_FALSE(second.particle_instances().generated);
    first.draw(world.camera, frame, FrameExecution::Queued);
    second.draw(world.camera, frame);
    auto const     a = first.capture_linear(frame.output);
    auto const     b = second.capture_linear(frame.output);
    constexpr auto center = 4U * (48U * 128U + 64U);
    ASSERT_EQ(a.pixels[center + 3U], 1.F);
    ASSERT_EQ(b.pixels[center + 3U], 1.F);
    EXPECT_LT(b.pixels[center], -.01F);
    EXPECT_NEAR(a.pixels[center], 2.F * b.pixels[center], .0001F);
    second.reset_surface_history();
    second.draw(world.camera, frame);
    EXPECT_EQ(second.capture_linear(frame.output).pixels[center + 3U], 0.F);
}
} // namespace
