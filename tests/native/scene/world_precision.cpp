#include "tests/native/scene/scene_fixture.h"
#include "tests/support/graphics.h"
#include "engine/assets/engine_content.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/physics/physics_world.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/scene/document.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
using namespace DirectX;
using Clock = std::chrono::steady_clock;

constexpr std::array      distances_m{0.F, 1'000.F, 100'000.F};
constexpr unsigned        extent = 192;
constexpr float           thickness_m = 1.F / 32.F;
constexpr float           width_m = 1.F + 1.F / 64.F;
constexpr float           front_depth_m = 1.5F;
constexpr float           pixels_per_m = .5F * extent / front_depth_m; // 90 degree vertical FOV, square image.
constexpr float           displacement_m = 1.F / 256.F;                // Exactly half an FP32 spacing at 100 km.
constexpr scene::EntityId root_id = 1, blocker_id = 2;

scene::SceneDocument round_trip(float translation_m) {
    scene::SceneDocument level;
    level.insert({.name = "Site", .position = {translation_m, 0, 0}, .id = root_id});
    scene::EntityRecord wall{.name = "Blocker", .position = {-displacement_m, 0, 0}, .id = blocker_id, .parent = root_id};
    XMStoreFloat4x4(&wall.local_basis, XMMatrixScaling(-width_m, 1.5F, thickness_m));
    wall.components.static_mesh = scene::StaticMeshComponent{.mesh = assets::engine_primitive_id(assets::PrimitiveKind::Box)};
    wall.components.collider = scene::ColliderComponent{};
    level.insert(std::move(wall));
    scene::EntityRecord floor{.name = "Floor", .position = {0, -1.25F, 0}, .id = 3, .parent = root_id};
    floor.components.collider = scene::ColliderComponent{.dimensions_m = {4, 1, 6}};
    level.insert(std::move(floor));
    auto restored = test::scene_from_bytes(test::scene_bytes(assets::new_asset_id(), "Precision", level));
    for (auto id : level.entities()) {
        auto const& before = level.get<scene::TransformComponent>(id);
        auto const& after = restored.get<scene::TransformComponent>(id);
        EXPECT_EQ(before.position.x, after.position.x);
        EXPECT_EQ(before.position.y, after.position.y);
        EXPECT_EQ(before.position.z, after.position.z);
        EXPECT_EQ(before.local_basis._11, after.local_basis._11);
        EXPECT_EQ(before.local_basis._22, after.local_basis._22);
        EXPECT_EQ(before.local_basis._33, after.local_basis._33);
    }
    return restored;
}

// Experiment only. Subtract an exactly representable origin from a detached
// root before composing its children. Subtracting after evaluation cannot
// recover sub-ULP placement. A production solution must also key view history,
// acceleration and physics by origin without duplicating whole documents.
scene::SceneDocument anchored(scene::SceneDocument const& source, float origin_m) {
    auto copy = source;
    copy.patch<scene::TransformComponent>(root_id, [origin_m](auto& root) { root.position.x -= origin_m; });
    return copy;
}

enum class Precision { Float, Anchored, DoubleAbsolute, DoubleRelative };
constexpr std::array modes{Precision::Float, Precision::Anchored, Precision::DoubleAbsolute, Precision::DoubleRelative};
constexpr std::array labels{"float", "root-anchor", "double-absolute", "double-relative"};

bool relative_frame(Precision mode) { return mode == Precision::Anchored || mode == Precision::DoubleRelative; }

// Test-only reference for this two-level Scene. Match the row-vector
// local * parent order in EntityTransforms. Keep all 16 components wide
// through composition. The two double controls differ only at handoff.
using WideMatrix = std::array<std::array<double, 4>, 4>;

WideMatrix local_matrix(scene::TransformComponent const& transform) {
    WideMatrix result{};
    for (unsigned row = 0; row < 3; ++row) {
        for (unsigned col = 0; col < 3; ++col)
            result[row][col] = transform.local_basis.m[row][col];
    }
    result[3] = {transform.position.x, transform.position.y, transform.position.z, 1.};
    return result;
}

WideMatrix compose(WideMatrix const& local, WideMatrix const& parent) {
    WideMatrix result{};
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned col = 0; col < 4; ++col) {
            for (unsigned k = 0; k < 4; ++k)
                result[row][col] += local[row][k] * parent[k][col];
        }
    }
    return result;
}

scene::SceneDocument evaluate(scene::SceneDocument const& source, Precision mode, float origin_m) {
    if (mode == Precision::Float)
        return source;
    if (mode == Precision::Anchored)
        return anchored(source, origin_m);
    auto       copy = source;
    auto const parent = local_matrix(source.get<scene::TransformComponent>(root_id));
    // Reuse the production extraction, Jolt and ray paths with exactly the
    // same consumer frame. The parent is transform-only in this fixture.
    copy.patch<scene::TransformComponent>(root_id, [](auto& root) {
        root.position = {};
        XMStoreFloat4x4(&root.local_basis, XMMatrixIdentity());
    });
    for (auto id : source.entities()) {
        if (id == root_id)
            continue;
        EXPECT_EQ(source.get<scene::ParentComponent>(id).entity, root_id);
        auto const world = compose(local_matrix(source.get<scene::TransformComponent>(id)), parent);
        copy.patch<scene::TransformComponent>(id, [&](auto& child) {
            child.position = {static_cast<float>(world[3][0] - static_cast<double>(origin_m)), static_cast<float>(world[3][1]),
                              static_cast<float>(world[3][2])};
            for (unsigned row = 0; row < 3; ++row) {
                for (unsigned col = 0; col < 3; ++col)
                    child.local_basis.m[row][col] = static_cast<float>(world[row][col]);
            }
        });
    }
    return copy;
}

TEST(SceneWorldPrecision, DoubleCompositionNeedsARelativeHandoff) {
    auto const distant = round_trip(100000.F);
    auto const root = local_matrix(distant.get<scene::TransformComponent>(root_id));
    auto const child = local_matrix(distant.get<scene::TransformComponent>(blocker_id));
    auto const wide = compose(child, root);
    EXPECT_EQ(wide[3][0], 100000. - displacement_m);
    EXPECT_EQ(static_cast<float>(wide[3][0]), 100000.F);
    EXPECT_EQ(static_cast<float>(wide[3][0] - 100000.), -displacement_m);
    EXPECT_EQ(wide[0][0], -width_m);
    EXPECT_EQ(wide[2][2], thickness_m);
    std::cout << "World matrix bytes float/double " << sizeof(XMFLOAT4X4) << "/" << sizeof(WideMatrix) << '\n';
}

scene::Camera camera(float x) {
    scene::Camera result;
    result.position = {x, 0, -front_depth_m - .5F * thickness_m};
    result.vertical_fov_degrees = 90.F;
    return result;
}

float project_x(XMFLOAT3 center, scene::Camera const& eye) {
    center.z -= .5F * thickness_m;
    auto clip = XMVector3TransformCoord(XMLoadFloat3(&center), eye.view() * eye.projection(1.F));
    return XMVectorGetX(clip) * (.5F * extent);
}

renderer::RayAcceleration acceleration(scene::EvaluatedStaticMeshSection const& wall) {
    auto                             blas = renderer::build_ray_blas(wall.mesh->vertices, wall.mesh->indices);
    renderer::RayInstanceInput const placement{.blas = std::move(blas), .local_to_world = wall.transform, .key = wall.id};
    renderer::RayAcceleration        rays;
    rays.set_instances(std::span(&placement, 1U));
    return rays;
}

XMFLOAT2 contacts(scene::SceneDocument const& level, assets::AssetDatabase const& database, float site_x) {
    physics::PhysicsWorld simulation(level, database, {site_x, 0, 0});
    auto const            front = simulation.create_character({site_x, -.75F, -1.F});
    auto const            side = simulation.create_character({site_x - 1.5F, -.75F, 0});
    for (int tick = 0; tick < 40; ++tick) {
        simulation.set_character_velocity(front, {0, 0, 2.F});
        simulation.set_character_velocity(side, {2.F, 0, 0});
        simulation.step(.02F);
    }
    return {simulation.character_position(side).x - site_x, simulation.character_position(front).z};
}

TEST(SceneWorldPrecision, SceneRoundTripAndLocalAnchor) {
    assets::AssetDatabase database;
    XMFLOAT2              near_contact{};
    for (float distance : distances_m) {
        SCOPED_TRACE(distance);
        auto const authored = round_trip(distance);
        for (auto mode : modes) {
            bool const local = relative_frame(mode);
            SCOPED_TRACE(labels[static_cast<unsigned>(mode)]);
            auto const origin = local ? distance : 0.F;
            auto const site = distance - origin;
            auto const level = evaluate(authored, mode, origin);
            auto const world = scene::extract_render_world(level, database);
            ASSERT_EQ(world.sections.size(), 1U);
            auto const& wall = world.sections.front();
            ASSERT_EQ(wall.id, blocker_id);
            EXPECT_LT(wall.transform._11, 0.F);
            EXPECT_EQ(wall.transform._33, thickness_m);
            auto const hierarchy_error = (wall.transform._41 - site) + displacement_m;
            auto const eye = camera(site - .125F);
            auto const relative = wall.transform._41 - eye.position.x;
            auto const subtraction_error = double(relative) - (double(wall.transform._41) - double(eye.position.x));
            auto const screen_error = project_x({wall.transform._41, 0, 0}, eye) - (.125F - displacement_m) * pixels_per_m;
            auto const rays = acceleration(wall);
            // Parallel to the thin face so the hit distance tests the translated axis.
            auto const hit = rays.trace_nearest({.origin = {site - 2.F, .125F, 0}, .direction = {1, 0, 0}, .maximum = 3.F});
            ASSERT_TRUE(hit);
            auto const hit_error = hit->distance - (2.F - displacement_m - .5F * width_m);
            auto const contact = contacts(level, database, site);
            if (mode == Precision::Float && distance == 0) {
                near_contact = contact;
            }
            // Jolt character padding can separate the capsule from the wall.
            EXPECT_NEAR(contact.x, -.3F - .5F * width_m - displacement_m, .06F);
            EXPECT_NEAR(contact.y, -.3F - .5F * thickness_m, .06F);
            EXPECT_NEAR(contact.x, near_contact.x, .01F);
            EXPECT_NEAR(contact.y, near_contact.y, .01F);
            EXPECT_EQ(subtraction_error, 0.);
            bool const coarse = !local && distance == distances_m.back();
            EXPECT_NEAR(hierarchy_error, 0.F, coarse ? displacement_m : .00001F);
            EXPECT_NEAR(hit_error, 0.F, coarse ? .025F : .00025F);
            EXPECT_NEAR(screen_error, 0.F, coarse ? 1.F : .01F);
            std::cout << "Precision X=" << distance << " m mode=" << labels[static_cast<unsigned>(mode)]
                      << " hierarchy/subtraction/hit/contact-delta-X/Z m " << hierarchy_error << '/' << subtraction_error << '/'
                      << hit_error << '/' << contact.x - near_contact.x << '/' << contact.y - near_contact.y << " projection error px "
                      << screen_error << '\n';
        }
        // Include the detached copy and transform invalidation in the prototype cost.
        for (auto mode : modes) {
            bool const         local = relative_frame(mode);
            auto const         start = Clock::now();
            std::size_t        count = 0;
            constexpr unsigned iterations = 32U;
            for (unsigned i = 0; i < iterations; ++i) {
                auto world = mode != Precision::Float
                                 ? scene::extract_render_world(evaluate(authored, mode, local ? distance : 0.F), database)
                                 : scene::extract_render_world(authored, database);
                count += world.sections.size();
            }
            auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            EXPECT_EQ(count, iterations);
            std::cout << "Precision X=" << distance << " m mode=" << labels[static_cast<unsigned>(mode)] << " extraction ns/view "
                      << elapsed / iterations << '\n';
        }
    }
}

// Byte control for the same packed inverse matrices used by GPU ray queries.
// The independent renderer draws below exercise projection and motion math.
void check_transfer(graphics::Device& device, std::span<renderer::RayGpuInstance const> placements) {
    auto const                         bytes = std::as_bytes(placements);
    graphics::StaticBufferUpload const upload{.bytes = bytes, .final_state = D3D12_RESOURCE_STATE_COPY_SOURCE};
    auto const                         buffers = graphics::upload_static_buffers(device, std::span(&upload, 1U));
    auto  readback = graphics::create_buffer(device.native(), bytes.size(), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto& list = device.begin();
    list.CopyBufferRegion(readback.Get(), 0, buffers.front().Get(), 0, bytes.size());
    device.submit(true);
    void* data = nullptr;
    graphics::check(readback->Map(0U, nullptr, &data), "Read back translated ray placements");
    auto const            difference = std::memcmp(data, bytes.data(), bytes.size());
    constexpr D3D12_RANGE no_write{};
    readback->Unmap(0U, &no_write);
    EXPECT_EQ(difference, 0);
    std::cout << "Precision static transfer " << bytes.size() << " bytes, exact " << (difference == 0) << '\n';
}

TEST(SceneWorldPrecisionGpu, TwoViewsCrossAnAnchorWithoutMotionDrift) {
    assets::AssetDatabase database;
    graphics::Device      device(test::validation());
    auto                  resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer    moving(device, test::shader_assets(), resources);
    renderer::Renderer    stationary(device, test::shader_assets(), resources);
    std::array            views{&moving, &stationary};
    for (auto* view : views) {
        view->resize(extent, extent);
    }
    renderer::FrameOptions frame;
    frame.output = renderer::Output::MotionVectors;
    frame.temporal_antialiasing = false;
    frame.gpu_frustum_culling = false;
    std::array<std::array<std::vector<scene::EntityId>, 2>, 2> reference;
    std::vector<renderer::RayGpuInstance>                      placements;
    for (float distance : distances_m) {
        auto const source = round_trip(distance);
        for (auto mode : modes) {
            bool const local = relative_frame(mode);
            SCOPED_TRACE(distance);
            SCOPED_TRACE(labels[static_cast<unsigned>(mode)]);
            for (auto* view : views) {
                view->reset_surface_history();
            }
            for (unsigned pose = 0; pose < 2; ++pose) {
                for (unsigned index = 0; index < views.size(); ++index) {
                    SCOPED_TRACE(index);
                    // Only the first eye crosses a one-metre region boundary. Both
                    // view histories must track the same sub-centimetre object motion.
                    float const eye_x = distance + (index ? .25F : pose ? .125F : -.125F);
                    float const origin = local ? std::floor(eye_x) : 0.F;
                    auto        document = source;
                    if (pose) {
                        document.patch<scene::TransformComponent>(blocker_id, [](auto& object) { object.position.x = displacement_m; });
                    }
                    auto world = scene::extract_render_world(evaluate(document, mode, origin), database);
                    ASSERT_EQ(world.sections.size(), 1U);
                    auto const rays = acceleration(world.sections.front());
                    ASSERT_EQ(rays.instances().size(), 1U);
                    placements.push_back(rays.instances().front());
                    auto const eye = camera(eye_x - origin);
                    world.camera = eye;
                    auto& view = *views[index];
                    view.set_world(std::move(world), false);
                    view.draw(eye, frame);
                    auto const            ids = view.capture_surface_ids();
                    auto const            motion = view.capture_linear(frame.output);
                    constexpr std::size_t center = extent / 2 * extent + extent / 2;
                    ASSERT_EQ(ids.pixels.size(), extent * extent);
                    ASSERT_EQ(motion.pixels.size(), 4U * extent * extent);
                    ASSERT_EQ(ids.pixels[center], blocker_id);
                    auto& baseline = reference[index][pose];
                    if (distance == 0 && mode == Precision::Float) {
                        baseline = ids.pixels;
                    }
                    std::size_t changed = 0;
                    for (std::size_t p = 0; p < baseline.size(); ++p) {
                        changed += ids.pixels[p] != baseline[p];
                    }
                    bool const coarse = distance == distances_m.back() && !local;
                    // In the absolute FP32 control only the far silhouette
                    // may move by up to two columns per edge.
                    EXPECT_LE(changed, coarse ? 4U * extent : 0U);
                    auto const* sample = motion.pixels.data() + 4 * center;
                    EXPECT_EQ(sample[3], pose ? 1.F : 0.F);
                    if (pose) {
                        float const expected = ((index ? 0.F : .25F) - 2.F * displacement_m) * pixels_per_m;
                        float const observed = sample[0] * extent;
                        EXPECT_NEAR(observed, expected, coarse ? 1.F : .02F);
                        EXPECT_NEAR(sample[1] * extent, 0.F, .02F);
                        std::cout << "Precision X=" << distance << " m mode=" << labels[static_cast<unsigned>(mode)] << " camera=" << index
                                  << " mask changes " << changed << " backward motion error px " << observed - expected << '\n';
                    }
                }
            }
        }
    }
    check_transfer(device, placements);
}
} // namespace
