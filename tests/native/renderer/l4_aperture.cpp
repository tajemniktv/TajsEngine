#include "engine/scene/document.h"
#include "engine/scene/render_world.h"
#include "tests/native/renderer/direct_light_fixture.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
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

// Integral over [left,right] x [-.5,.5] for unit emitted radiance.
double rectangle(double d, double left, double right) {
    auto primitive = [d](double x) {
        double r = std::hypot(x, d), s = std::hypot(.5, d);
        return x / r * std::atan(.5 / r) + .5 / s * std::atan(x / s);
    };
    return primitive(right) - primitive(left);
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
    for (bool dense : {false, true})
        for (bool disk : {false, true}) {
            SCOPED_TRACE(dense);
            for (auto primary : test::primary_cases) {
                primary.apply(frame);
                SCOPED_TRACE(primary.label);
                for (float offset : {0.F, 1.5F}) {
                    SCOPED_TRACE(offset);
                    for (float distance : {.5F, 1.F, 2.F, 8.F}) {
                        SCOPED_TRACE(testing::Message() << "disk=" << disk << " distance=" << distance);
                        scene::SceneDocument scene;
                        auto                 id = scene.insert({.name = "Aperture", .position = {offset, 0, -.5F - distance}, .id = 2});
                        scene.set<scene::LightComponent>(id, {.kind = scene::LightKind::Area,
                                                              .properties = {.intensity = 8,
                                                                             .range = 0,
                                                                             .outer_degrees = 90,
                                                                             .shadows = false,
                                                                             .width_m = 2,
                                                                             .height_m = disk ? 2.F : 1.F,
                                                                             .ellipse = disk,
                                                                             .dense_aperture = dense}});
                        world.lights = scene::extract_render_world(scene).lights;
                        ASSERT_EQ(world.lights.size(), dense ? (disk ? 60U : 64U) : (disk ? 8U : 9U));
                        double intensity = 0;
                        for (auto const& element : world.lights) {
                            ASSERT_EQ(element.kind, scene::LightKind::Area);
                            ASSERT_GT(element.properties.intensity, 0);
                            intensity += element.properties.intensity;
                        }
                        EXPECT_NEAR(intensity, 8., 1e-6);
                        test::publish(viewer, world, frame.software_primary());
                        viewer.draw(world.camera, frame);
                        ASSERT_TRUE(primary.matches(viewer.frame_plan()));
                        auto   image = viewer.capture_linear(frame.output);
                        double expected = 8 * aperture_lux(disk, distance) / std::numbers::pi;
                        if (offset > 0) {
                            if (disk) {
                                // Projected solid angle of an off-axis unit disk.
                                double a = distance * distance + offset * offset - 1;
                                expected = 4 * (1 - a / std::hypot(a, 2. * distance)) / std::numbers::pi;
                            } else
                                expected = 4 * rectangle(distance, offset - 1, offset + 1) / std::numbers::pi;
                        }
                        double discrete = 0;
                        for (auto const& e : world.lights) {
                            double r = std::hypot(e.position.x, e.position.y, distance);
                            discrete += e.properties.intensity * distance * distance / (std::numbers::pi * r * r * r * r);
                        }
                        // Gate the continuous integral independently of the extracted samples.
                        for (unsigned c = 0; c < 3; ++c) {
                            double measured = image.pixels.at((side * side / 2) * 4 + c);
                            if (c == 0)
                                std::cout << "Aperture dense=" << dense << " disk=" << disk << " offset=" << offset << " d=" << distance
                                          << " radiance=" << measured << " exact=" << expected << " relative=" << measured / expected - 1
                                          << '\n';
                            EXPECT_NEAR(measured, discrete, discrete * .002);
                            if (dense) {
                                EXPECT_NEAR(measured, expected, expected * (distance == .5F ? .004 : .0025));
                            } else if (offset == 0 && distance >= 1) {
                                EXPECT_NEAR(measured, expected, expected * (distance == 1 ? (disk ? .008 : .028) : .0025));
                            } else if (offset > 0 && distance >= 2) {
                                EXPECT_NEAR(measured, expected, expected * .01);
                            }
                        }
                    }
                }
            }
        }
}

TEST(RendererL4ApertureGpu, EmissiveRectangle) {
    using test::direct_light::square;
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(64, 64);
    scene::RenderWorldSnapshot world;
    world.environment.strength = 0;
    world.camera.position = {0, 0, -3};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = .002F;
    auto receiver = square(1, false);
    receiver.material.base_color = {1, 1, 1};
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_bounces = 2;
    frame.reference_samples = 16;
    frame.reference_samples_per_frame = 16;
    frame.mesh_light_sampling = true;
    for (float d : {1.F, 2.F})
        for (unsigned tiles : {1U, 4U})
            for (int mode : {0, 1, 2}) {
                SCOPED_TRACE(testing::Message() << "distance=" << d << " tiles=" << tiles << " mode=" << mode);
                world.sections = {receiver};
                float width = 2.F / tiles;
                for (unsigned i = 0; i < tiles; ++i) {
                    auto lamp = square(2 + i, mode != 2);
                    test::set_scale(lamp, {width, 1, 1});
                    test::set_translation(lamp, {.5F + (i + .5F) * width, 0, -d});
                    lamp.material.emission = {4, 2, 1};
                    world.sections.push_back(lamp);
                }
                if (mode == 1) {
                    // A black half-plane at half distance blocks exactly the upper half by symmetry.
                    auto mask = square(9, true);
                    mask.material.double_sided = true;
                    mask.material.base_color = {0, 0, 0};
                    test::set_scale(mask, {1.5F, 1, 1});
                    test::set_translation(mask, {.875F, .5F, -d * .5F});
                    world.sections.push_back(mask);
                }
                test::publish(viewer, world, true);
                viewer.draw(world.camera, frame);
                ASSERT_EQ(viewer.path_samples(), 16U);
                ASSERT_TRUE(viewer.frame_plan().effective.mesh_light_sampling);
                auto image = viewer.capture_linear(frame.output);
                ASSERT_EQ(image.pixels.size(), 64 * 64 * 4U);
                for (unsigned c = 0; c < 3; ++c) {
                    double mean = 0;
                    for (size_t i = c; i < image.pixels.size(); i += 4)
                        mean += image.pixels[i];
                    mean /= 64 * 64;
                    double expected = (4U >> c) * rectangle(d, .5, 2.5) / std::numbers::pi * (mode == 0 ? 1. : mode == 1 ? .5 : 0.);
                    if (c == 0)
                        std::cout << "Mesh d=" << d << " tiles=" << tiles << " mode=" << mode << " measured=" << mean
                                  << " exact=" << expected << '\n';
                    // 65,536 paths per case. Back-facing panels must contribute exactly zero.
                    EXPECT_NEAR(mean, expected, expected * .025);
                }
            }
}
}
