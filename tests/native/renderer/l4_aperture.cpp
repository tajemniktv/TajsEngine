#include "engine/scene/document.h"
#include "engine/scene/render_world.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <cmath>
#include <iostream>
#include <numbers>

namespace {
using namespace tajs;

// Unit on-axis candela, uniform radiance, coaxial parallel receiver.
// Integrate d²/(d²+x²+y²)² over the aperture and divide by its area.
// For a rectangle the integrand is half the planar divergence of
// (x,y)/(d²+x²+y²), so only four edge integrals remain.
double aperture_lux(bool disk, double d) {
    if (disk)
        return 1 / (d * d + 1);
    auto edge = [d](double a, double b) {
        double r = std::hypot(d, a);
        return a / r * std::atan(b / r);
    };
    return (edge(1, .5) + edge(.5, 1)) / (2 * 1 * .5);
}

TEST(RendererL4ApertureGpu, ContinuousIrradiance) {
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
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::Off;
    frame.ambient_occlusion = false;
    renderer::select_frame_output(frame, renderer::Output::DirectDiffuse);
    for (bool disk : {false, true}) {
        for (float distance : {1.F, 2.F, 8.F}) {
            SCOPED_TRACE(testing::Message() << "disk=" << disk << " distance=" << distance);
            scene::SceneDocument scene;
            auto                 id = scene.insert({.name = "Aperture", .position = {0, 0, -.5F - distance}, .id = 2});
            scene.set<scene::LightComponent>(id, {.kind = scene::LightKind::Area,
                                                  .properties = {.intensity = 8,
                                                                 .range = 0,
                                                                 .outer_degrees = 90,
                                                                 .shadows = false,
                                                                 .width_m = 2,
                                                                 .height_m = disk ? 2.F : 1.F,
                                                                 .ellipse = disk}});
            world.lights = scene::extract_render_world(scene).lights;
            ASSERT_EQ(world.lights.size(), disk ? 8U : 9U);
            double intensity = 0;
            for (auto const& element : world.lights) {
                ASSERT_EQ(element.kind, scene::LightKind::Area);
                ASSERT_GT(element.properties.intensity, 0);
                intensity += element.properties.intensity;
            }
            EXPECT_NEAR(intensity, 8., 1e-6);
            test::publish(viewer, world, false);
            viewer.draw(world.camera, frame);
            auto   image = viewer.capture_linear(frame.output);
            double expected = 8 * aperture_lux(disk, distance) / std::numbers::pi;
            // Allow finite quadrature error at one aperture radius. Beyond
            // that require agreement to 0.25%, including target quantization.
            double tolerance = distance == 1 ? (disk ? .008 : .028) : .0025;
            for (unsigned c = 0; c < 3; ++c) {
                double measured = image.pixels.at((side * side / 2) * 4 + c);
                if (c == 0)
                    std::cout << "Aperture disk=" << disk << " d=" << distance << " radiance=" << measured << " exact=" << expected
                              << " relative=" << measured / expected - 1 << '\n';
                EXPECT_NEAR(measured, expected, expected * tolerance);
            }
        }
    }
}
}
