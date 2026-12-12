#include "engine/renderer/emitters/mesh_lights.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <cmath>
#include <numbers>

namespace {
using namespace tajs;

scene::EvaluatedStaticMeshSection square(scene::EntityId id, bool positive_z) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-0.5F, -0.5F, 0};
    mesh->max = {0.5F, 0.5F, 0};
    for (auto const corner : {DirectX::XMFLOAT2{-0.5F, -0.5F}, {0.5F, -0.5F}, {0.5F, 0.5F}, {-0.5F, 0.5F}}) {
        assets::MeshVertex vertex;
        vertex.position = {corner.x, corner.y, 0};
        vertex.normal = {0, 0, positive_z ? 1.F : -1.F};
        mesh->vertices.push_back(vertex);
    }
    if (positive_z) {
        mesh->indices = {0, 1, 2, 0, 2, 3};
    } else {
        mesh->indices = {0, 2, 1, 0, 3, 2};
    }
    scene::EvaluatedStaticMeshSection section;
    section.id = id;
    section.mesh = std::move(mesh);
    section.material.double_sided = false;
    section.material.specular_factor = 0;
    DirectX::XMStoreFloat4x4(&section.transform, DirectX::XMMatrixIdentity());
    return section;
}

TEST(RendererMeshLights, WorldAreaAndEmittedPower) {
    auto unit_lamp = square(1, true);
    unit_lamp.material.emission = {1, 1, 1};
    auto large = unit_lamp;
    large.id = 2;
    test::set_scale(large, {-1, 2, 1});
    test::set_translation(large, {2, 3, 4});
    large.material.emission_strength = 1.5F;
    auto dark = unit_lamp;
    dark.id = 3;
    dark.material.emission_strength = 0;
    auto const lights = renderer::build_mesh_lights(std::array{unit_lamp, dark, large});
    ASSERT_EQ(lights.size(), 4U);
    EXPECT_EQ(lights[0].cdf, 0.125F);
    EXPECT_EQ(lights[1].cdf, 0.25F);
    EXPECT_EQ(lights[2].cdf, 0.625F);
    EXPECT_EQ(lights[3].cdf, 1.F);
    EXPECT_EQ(lights[3].instance, 2U);
    EXPECT_EQ(lights[3].source_triangle, 1U);
    EXPECT_EQ(lights[3].origin.x, 2.5F);
    EXPECT_EQ(lights[3].origin.y, 2.F);
    EXPECT_EQ(lights[3].origin.z, 4.F);
}

struct Estimate {
    double mean = 0;
    double variance = 0;
};

TEST(RendererMeshLightsGpu, DiffuseSquareAndBlocker) {
    graphics::Device   device(test::use_warp(), test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(64, 64);
    scene::RenderWorldSnapshot world;
    world.environment.strength = 0;
    world.camera.position = {0, 0, -3};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 0.02F;
    auto receiver = square(1, false);
    receiver.material.base_color = {1, 1, 1};
    auto lamp = square(2, true);
    test::set_translation(lamp, {0.75F, 0, -1});
    test::set_scale(lamp, {0.5F, 0.5F, 1});
    lamp.material.emission = {10, 10, 10};
    world.sections = {receiver, lamp};
    test::publish(viewer, world, true);

    // Independent midpoint integral for a white Lambertian patch facing
    // a parallel area source one metre away. Both cosines equal 1/r.
    constexpr int n = 128;
    double        expected = 0;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            double const x = 0.5 + 0.5 * (i + 0.5) / n;
            double const y = -0.25 + 0.5 * (j + 0.5) / n;
            double const r2 = 1 + x * x + y * y;
            expected += 10.0 * 0.25 / (std::numbers::pi * n * n * r2 * r2);
        }
    }
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_bounces = 2;
    frame.reference_samples = 16;
    frame.reference_samples_per_frame = 16;
    auto const estimate = [&] {
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.path_samples(), frame.reference_samples);
        EXPECT_TRUE(viewer.frame_plan().executes(renderer::Stage::Reference));
        auto const image = viewer.capture_linear(frame.output);
        double     mean = 0, second = 0;
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            double const sample = image.pixels[i];
            mean += sample;
            second += sample * sample;
        }
        double const pixels = image.width * image.height;
        mean /= pixels;
        return Estimate{mean, second / pixels - mean * mean};
    };
    auto const control = estimate();
    frame.mesh_light_sampling = true;
    auto const mixed = estimate();
    // 65536 paths. Allow sampling error in the rare BSDF hits and the small
    // finite receiver footprint. A duplicated light contribution fails both.
    EXPECT_NEAR(control.mean, expected, 0.10 * expected);
    EXPECT_NEAR(mixed.mean, expected, 0.012 * expected);
    EXPECT_LT(mixed.variance, control.variance * 0.1);
    world.sections[1].material.emission_strength = 2;
    test::publish(viewer, world, true);
    EXPECT_NEAR(estimate().mean, mixed.mean * 2, 1e-5);
    auto blocker = square(3, false);
    test::set_scale(blocker, {0.4F, 0.4F, 1});
    test::set_translation(blocker, {0.375F, 0, -0.5F});
    blocker.material.double_sided = true;
    world.sections.push_back(blocker);
    test::publish(viewer, world, true);
    EXPECT_EQ(estimate().mean, 0.0);
    world.sections = {receiver};
    test::publish(viewer, world, true);
    EXPECT_EQ(estimate().mean, 0.0);
}
} // namespace
