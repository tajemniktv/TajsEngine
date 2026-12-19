#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include <cmath>
#include <numbers>

namespace {
using namespace tajs;
using namespace tajs::renderer;

// At 90 degrees and z=6 from the front face, pixel centers are 12/121 m apart.
// Both lights send the center ray through (2,0,-2). The caster spans
// x=[1.25,2.75], |y|<=.75, z=[-2.1,-1.9]. At z=-2 the central
// patch maps to x=2+x_receiver (sun) or 2+x_receiver/2 (point).
// Both vertical patches miss even at the slab faces. None of the three
// camera footprints overlaps the caster. Avoid any shadow-edge tolerance.
constexpr unsigned side = 121;

scene::RenderWorldSnapshot fixture(bool local, float offset) {
    scene::RenderWorldSnapshot world;
    world.camera.position = {0, 0, -6};
    world.camera.vertical_fov_degrees = 90;
    world.environment.strength = 0;
    auto receiver = test::section(1);
    receiver.material.base_color = {1, 1, 1};
    receiver.material.metallic = 0;
    receiver.material.specular_factor = 0;
    test::set_scale(receiver, {12, 12, .25F});
    test::set_translation(receiver, {0, 0, .125F});
    world.sections.push_back(receiver);
    if (offset > 0) {
        auto caster = test::section(2);
        test::set_scale(caster, {1.5F, 1.5F, .2F});
        test::set_translation(caster, {offset, 0, -offset});
        world.sections.push_back(caster);
    }
    scene::EvaluatedLight light;
    light.entity = 3;
    light.kind = local ? scene::LightKind::Point : scene::LightKind::Directional;
    light.position = {4, 0, -4};
    light.properties.direction = {std::sqrt(.5F), 0, -std::sqrt(.5F)};
    light.properties.intensity = local ? 120.F : 4.F;
    light.properties.shadows = true;
    world.lights.push_back(light);
    return world;
}

TEST(RendererL4VisibilityGpu, OpaqueBlocker) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    for (auto primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        for (bool local : {false, true}) {
            SCOPED_TRACE(local ? "point" : "directional");
            for (auto technique : {Technique::Off, Technique::Hard, Technique::RayTraced}) {
                bool const rays = technique == Technique::RayTraced;
                SCOPED_TRACE(static_cast<int>(technique));
                auto const   expected = rays                          ? FrameProvider::RayTracedShadows
                                        : technique == Technique::Off ? FrameProvider::UnoccludedLights
                                                                      : FrameProvider::HardShadows;
                FrameOptions frame{.technique = technique, .ambient_occlusion = false};
                frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
                frame.transmission = frame.participating_media = false;
                primary.apply(frame);
                frame.debug_light = local ? 1 : 0;
                // At offset 5 the slab lies beyond the point source but still
                // intersects the unbounded directional shadow ray.
                for (float offset : {0.F, 2.F, 5.F, 0.F}) {
                    SCOPED_TRACE(offset);
                    bool const blocked = technique != Technique::Off && offset > 0 && (!local || offset < 4);
                    auto       world = fixture(local, offset);
                    test::publish(viewer, world, rays || frame.software_primary());
                    for (auto output : {Output::ShadowVisibility, Output::DirectDiffuse}) {
                        SCOPED_TRACE(static_cast<int>(output));
                        if (technique == Technique::Off && output == Output::ShadowVisibility)
                            continue;
                        select_frame_output(frame, output);
                        viewer.draw(world.camera, frame);
                        auto const& plan = viewer.frame_plan();
                        ASSERT_TRUE(plan.available());
                        ASSERT_TRUE(primary.matches(plan));
                        ASSERT_EQ(plan.visibility.effective, expected);
                        if (local)
                            ASSERT_EQ(plan.trace_local_shadows, rays);
                        auto image = viewer.capture_linear(output);
                        ASSERT_EQ(image.pixels.size(), side * side * 4U);
                        for (int dy : {-25, 0, 25}) {
                            bool const lit = !blocked || dy != 0;
                            for (int y = 59 + dy; y <= 61 + dy; ++y) {
                                for (int x = 59; x <= 61; ++x) {
                                    float const value = image.pixels[4 * (y * side + x)];
                                    ASSERT_TRUE(std::isfinite(value));
                                    if (output == Output::ShadowVisibility || !lit) {
                                        ASSERT_NEAR(value, lit ? 1.F : 0.F, .0001F) << x << "," << y;
                                    } else {
                                        // White Lambertian. Reconstruct the receiver from the
                                        // pinhole camera without reading renderer depth.
                                        double const dx = 4 - (x - 60) * 12. / side;
                                        double const dy_world = (y - 60) * 12. / side;
                                        double const r = std::hypot(dx, dy_world, 4.);
                                        double const lux = local ? 480 / (r * r * r) : 4 / std::sqrt(2.);
                                        ASSERT_NEAR(value, lux / std::numbers::pi, .001) << x << "," << y;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
} // namespace
