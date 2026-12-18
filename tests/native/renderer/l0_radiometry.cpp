#include "engine/assets/image_based_environment.h"
#include "engine/renderer/emitters/lights.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace {
using namespace tajs;
constexpr double pi = std::numbers::pi;

TEST(RendererL0Radiometry, ChromaticityPreservesPhotometricMagnitude) {
    // Rec.709 linear primaries, no transfer function or radiometric efficacy conversion.
    constexpr double y = .2126 + .7152 / 2 + .0722 / 4;
    for (float scale : {1e-20F, 1.F, 1e20F}) {
        auto const rgb = renderer::photometric_rgb({scale, scale / 2, scale / 4}, 80.F);
        EXPECT_NEAR(rgb.x, 80 / y, 4e-5);
        EXPECT_NEAR(rgb.y, 40 / y, 4e-5);
        EXPECT_NEAR(rgb.z, 20 / y, 4e-5);
        EXPECT_NEAR(.2126 * rgb.x + .7152 * rgb.y + .0722 * rgb.z, 80, 2e-5);
    }
    auto const black = renderer::photometric_rgb({0, 0, 0}, 80.F);
    EXPECT_EQ(black.x, 0);
    EXPECT_EQ(black.y, 0);
    EXPECT_EQ(black.z, 0);
    EXPECT_EQ(renderer::photometric_rgb({1, 0, 0}, 0).x, 0);
}

TEST(RendererL0Radiometry, ConeAnglesAreHalfAnglesInDegrees) {
    scene::RenderWorldSnapshot world;
    auto&                      spot = world.lights.emplace_back();
    spot.kind = scene::LightKind::Spot;
    spot.properties.inner_degrees = 30;
    spot.properties.outer_degrees = 60;
    spot.properties.color = {1, 1, 1};
    spot.properties.intensity = 17;
    auto const lights = renderer::build_lights(world);
    ASSERT_EQ(lights.size(), 1U);
    EXPECT_NEAR(lights.front().inner_cosine, std::sqrt(3.) / 2, 1e-6);
    EXPECT_NEAR(lights.front().outer_cosine, .5, 1e-6);
    EXPECT_NEAR(lights.front().radiance.y, 17, 1e-5);
}

TEST(RendererL0Radiometry, LambertianCosineIntegralAndHemisphere) {
    // Incoming radiance L(w) = 2 + w_z in source coordinates. Integration
    // against max(n.w,0) gives pi*(2 + 2*n_z/3). Project that irradiance
    // onto the normalized constant and axial harmonics by their moments.
    assets::ImageBasedEnvironment environment;
    environment.irradiance[0].x = static_cast<float>(2 * pi * std::sqrt(4 * pi));
    environment.irradiance[2].x = static_cast<float>((2 * pi / 3) * std::sqrt(4 * pi / 3));
    auto const sample = [&](DirectX::XMFLOAT3 direction) { return assets::image_based_diffuse(environment, direction).x; };
    EXPECT_NEAR(sample({0, 0, -1}), 8. / 3, 1e-6);
    EXPECT_NEAR(sample({0, 0, 1}), 4. / 3, 1e-6);
    EXPECT_NEAR(sample({3, 0, -4}), 2. + 8. / 15, 1e-6);
    EXPECT_NEAR(sample({0, 2, 0}), 2., 1e-6);
    EXPECT_THROW(sample({0, 0, 0}), std::invalid_argument);
    EXPECT_THROW(sample({0, 0, std::numeric_limits<float>::infinity()}), std::invalid_argument);
}

TEST(RendererL0RadiometryGpu, CandelaDistanceAndCosine) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    constexpr unsigned side = 9;
    viewer.resize(side, side);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto& box = world.sections.emplace_back(test::section(1));
    box.material.base_color = {1, 1, 1};
    box.material.metallic = 0;
    box.material.specular_factor = 0;
    auto& light = world.lights.front();
    light.entity = 2;
    light.kind = scene::LightKind::Point;
    light.properties.shadows = false;
    light.properties.color = {1, 1, 1};
    light.properties.intensity = 8;
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::Off;
    frame.ambient_occlusion = false;
    renderer::select_frame_output(frame, renderer::Output::DirectDiffuse);

    // Center sample sees the near face at z=-0.5 m. The unit white
    // Lambertian receiver returns incident illuminance divided by pi.
    auto const check = [&](DirectX::XMFLOAT3 position, float range, double lux) {
        light.position = position;
        light.properties.range = range;
        test::publish(viewer, world, false);
        viewer.draw(world.camera, frame);
        auto const image = viewer.capture_linear(frame.output);
        for (unsigned c = 0; c < 3; ++c) {
            EXPECT_NEAR(image.pixels.at((side * side / 2) * 4 + c), lux / pi, 2e-4) << "lux " << lux;
        }
    };
    check({0, 0, -1.5F}, 10, 8);
    check({0, 0, -2.5F}, 10, 2);
    check({3, 0, -4.5F}, 10, 8. * .8 / 25);
    check({0, 0, -2.5F}, 1, 0);
    check({0, 0, 1}, 10, 0);
}
} // namespace
