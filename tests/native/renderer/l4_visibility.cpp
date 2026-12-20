#include "engine/scene/document.h"
#include "engine/scene/render_world.h"
#include "tests/native/renderer/direct_light_fixture.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <cmath>
#include <iostream>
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
        for (auto kind : {scene::LightKind::Directional, scene::LightKind::Point, scene::LightKind::Spot}) {
            bool local = kind != scene::LightKind::Directional;
            SCOPED_TRACE(static_cast<int>(kind));
            SCOPED_TRACE(local ? "point" : "directional");
            for (auto technique :
                 {Technique::Off, Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
                bool const rays = technique == Technique::RayTraced;
                SCOPED_TRACE(static_cast<int>(technique));
                auto const   expected = rays                                       ? FrameProvider::RayTracedShadows
                                        : technique == Technique::Off              ? FrameProvider::UnoccludedLights
                                        : technique == Technique::Filtered         ? FrameProvider::FilteredShadows
                                        : technique == Technique::ContactHardening ? FrameProvider::ContactHardeningShadows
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
                    if (kind == scene::LightKind::Spot) {
                        auto& light = world.lights.front();
                        light.kind = kind;
                        light.properties.direction = {-std::sqrt(.5F), 0, std::sqrt(.5F)};
                        light.properties.inner_degrees = 40;
                        light.properties.outer_degrees = 50;
                    }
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
                        if (output == Output::ShadowVisibility && offset == 2) {
                            // At the nearest slab face to the point source the shadow extends
                            // to .75 * 4 / 1.9 m. Parallel rays preserve the blocker height.
                            // Check both penumbrae and the signed integral along the center line.
                            double half = (local ? .75 * 4 / 1.9 : .75) * side / 12;
                            double obscured = 0;
                            for (int row = -30; row <= 30; ++row) {
                                float v = image.pixels[4 * ((60 + row) * side + 60)];
                                ASSERT_TRUE(std::isfinite(v) && v >= 0 && v <= 1);
                                obscured += 1 - v;
                                bool sharp = rays || technique == Technique::Hard;
                                if (sharp || std::abs(std::abs(row) - half) > 3)
                                    EXPECT_NEAR(v, std::abs(row) > half ? 1. : 0., .001) << row;
                            }
                            EXPECT_NEAR(obscured, 2 * half, 1.);
                        }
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

TEST(RendererL4VisibilityGpu, MovingBlockerAndLight) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    for (auto primary : test::primary_cases)
        for (bool local : {false, true})
            for (auto method : {Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced})
                for (bool pages : {false, true}) {
                    if (pages && traces_shadows(method))
                        continue;
                    SCOPED_TRACE(int(method));
                    SCOPED_TRACE(testing::Message() << primary.label << " local=" << local << " pages=" << pages);
                    FrameOptions frame{.technique = method, .ambient_occlusion = false};
                    primary.apply(frame);
                    frame.paged_local_shadows = local && pages;
                    frame.directional_shadow_pages = !local && pages;
                    select_frame_output(frame, Output::DirectDiffuse);
                    auto world = fixture(local, 2);
                    enum Edit { Initial, MoveOut, MoveBack, TurnAway, Disable, Enable, Cutout, Solid, NoCast };
                    for (auto step : {Initial, MoveOut, MoveBack, TurnAway, Disable, Enable, Cutout, Solid, NoCast}) {
                        SCOPED_TRACE(int(step));
                        auto& light = world.lights.front();
                        if (step == MoveOut)
                            test::set_translation(world.sections.back(), {2, 2, -2});
                        if (step == MoveBack)
                            test::set_translation(world.sections.back(), {2, 0, -2});
                        if (step == TurnAway) {
                            light.position.x = -4;
                            light.properties.direction.x *= -1;
                        }
                        if (step == Disable) {
                            light.position.x = 4;
                            light.properties.direction.x *= -1;
                            light.properties.shadows = false;
                        }
                        if (step == Enable)
                            light.properties.shadows = true;
                        if (step >= Cutout) {
                            auto& caster = world.sections.back();
                            caster.material.alpha_cutoff = .5F;
                            caster.material.opacity = step == Cutout ? .25F : .75F;
                            caster.casts_shadows = step != NoCast;
                        }
                        test::publish(viewer, world, frame.software_primary() || traces_shadows(method));
                        int settled = 0;
                        for (int repeat = 0; repeat < 10 && settled < 2; ++repeat) {
                            viewer.draw(world.camera, frame);
                            auto const& plan = viewer.frame_plan();
                            ASSERT_TRUE(plan.available() && primary.matches(plan));
                            if (step == Initial) {
                                ASSERT_EQ(plan.effective.technique, method);
                                if (pages)
                                    ASSERT_TRUE(local ? plan.effective.paged_local_shadows : plan.directional_pages.admitted);
                            }
                            // Test every intermediate draw, then require a second settled draw without map regeneration.
                            if (settled || step == Disable || traces_shadows(method))
                                EXPECT_FALSE(plan.executes(local ? Stage::LocalShadows : Stage::Shadow));
                            auto   image = viewer.capture_linear(frame.output);
                            double lux = local ? 120. / 32 : 4.;
                            bool   lit = step == MoveOut || step == TurnAway || step == Disable || step == Cutout || step == NoCast;
                            EXPECT_NEAR(image.pixels.at(4 * (side * side / 2)), lit ? lux / (std::sqrt(2.) * std::numbers::pi) : 0., .001)
                                << repeat;
                            if (!viewer.shadows_pending())
                                ++settled;
                            else
                                EXPECT_EQ(settled, 0);
                        }
                        ASSERT_EQ(settled, 2);
                    }
                }
}

TEST(RendererL4VisibilityGpu, PartialAperture) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    auto world = fixture(true, 2);
    for (bool disk : {false, true}) {
        SCOPED_TRACE(disk);
        scene::SceneDocument doc;
        auto                 id = doc.insert({.name = "Panel", .position = {4, 0, -4}, .id = 3});
        doc.set<scene::LightComponent>(id, {.kind = scene::LightKind::Area,
                                            .properties = {.intensity = 120,
                                                           .range = 0,
                                                           .outer_degrees = 90,
                                                           .shadows = true,
                                                           .width_m = 2,
                                                           .height_m = 2,
                                                           .ellipse = disk,
                                                           .dense_aperture = true}});
        world.lights = scene::extract_render_world(doc).lights;
        ASSERT_EQ(world.lights.size(), disk ? 60U : 64U);
        // The lower edge is on the symmetry plane, blocking the upper half.
        test::set_translation(world.sections.back(), {2, .75F, -2});
        for (auto primary : test::primary_cases)
            for (auto method : {Technique::Off, Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
                SCOPED_TRACE(testing::Message() << primary.label << " method=" << int(method));
                FrameOptions frame{.technique = method, .ambient_occlusion = false};
                primary.apply(frame);
                select_frame_output(frame, Output::DirectDiffuse);
                test::publish(viewer, world, frame.software_primary() || traces_shadows(method));
                viewer.draw(world.camera, frame);
                auto const& plan = viewer.frame_plan();
                ASSERT_TRUE(plan.available() && primary.matches(plan));
                ASSERT_EQ(plan.effective.technique, method);
                ASSERT_EQ(viewer.shadows_pending(), 0U);
                auto   image = viewer.capture_linear(frame.output);
                double peak = 0, sum = 0;
                for (int row = -12; row <= 12; ++row) {
                    double const receiver_y = -row * 12. / side;
                    // The ray need only cross the blocked half-space at one of
                    // the slab faces. All x coordinates there are within its width.
                    double const edge = -receiver_y * (receiver_y > 0 ? 2.1 / 1.9 : 1.9 / 2.1);
                    // Integrate over the exact visible subrectangle using the
                    // divergence theorem, independently of the GPU sample grid.
                    auto corner = [](double x, double y) {
                        double a = std::hypot(4., x), b = std::hypot(4., y);
                        return .5 * (x / a * std::atan(y / a) + y / b * std::atan(x / b));
                    };
                    auto radiance = [&](double top) {
                        if (disk) {
                            // Integrate horizontal chords of the circular segment
                            // directly, independently of the radial sample rule.
                            constexpr int n = 256;
                            double        integral = 0;
                            double        dy = (top + 1) / n;
                            for (int j = 0; j < n; ++j) {
                                double y = -1 + (j + .5) * dy;
                                double dx = 2 * std::sqrt(1 - y * y) / n;
                                for (int i = 0; i < n; ++i) {
                                    double x = 4 + (i + .5 - n / 2) * dx;
                                    double r2 = 16 + x * x + (y - receiver_y) * (y - receiver_y);
                                    integral += 16 * dx * dy / (r2 * r2);
                                }
                            }
                            return 120 * integral / (std::numbers::pi * std::numbers::pi);
                        }
                        auto edge_value = [&](double y) { return corner(5, y - receiver_y) - corner(3, y - receiver_y); };
                        return 30 * (edge_value(top) - edge_value(-1)) / std::numbers::pi;
                    };
                    double full = radiance(1);
                    double expected = method == Technique::Off ? full : radiance(std::clamp(edge, -1., 1.));
                    double measured = image.pixels.at(4 * ((60 + row) * side + 60));
                    double error = std::abs(measured - expected) / full;
                    ASSERT_TRUE(std::isfinite(measured));
                    // On the disk, a 3x3 visibility filter can straddle the
                    // half-plane on the inner rings. Bound its center shift
                    // separately from the point-sampled visibility checks.
                    bool const filtered = method == Technique::Filtered || method == Technique::ContactHardening;
                    if (row == 0 && disk && filtered)
                        EXPECT_LT(error, .01);
                    else if (row == 0 || std::abs(edge) >= 1 || method == Technique::Off)
                        EXPECT_NEAR(measured, expected, .001) << row;
                    peak = std::max(peak, error);
                    sum += error * error;
                }
                std::cout << "PanelProfile disk=" << disk << " " << primary.label << " method=" << int(method) << " peak=" << peak
                          << " rms=" << std::sqrt(sum / 25) << '\n';
                // Hard maps include texel quantization. Guard both the
                // largest step and the error across the entire profile.
                EXPECT_LT(peak, method == Technique::Hard ? .06 : .04);
                EXPECT_LT(std::sqrt(sum / 25), .022);
            }
    }
}

TEST(RendererL4VisibilityGpu, IndependentSources) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    auto world = fixture(false, 2);
    world.lights.front().properties.color = {1, 0, 0};
    auto point = fixture(true, 0).lights.front();
    point.entity = 4;
    point.properties.color = {0, 1, 0};
    world.lights.push_back(point);
    for (auto primary : test::primary_cases)
        for (auto method : {Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
            FrameOptions frame{.technique = method, .ambient_occlusion = false};
            primary.apply(frame);
            select_frame_output(frame, Output::DirectDiffuse);
            for (unsigned mask = 0; mask < 4; ++mask) {
                SCOPED_TRACE(testing::Message() << primary.label << " method=" << int(method) << " mask=" << mask);
                world.lights[0].properties.shadows = (mask & 1) != 0;
                world.lights[1].properties.shadows = (mask & 2) != 0;
                test::publish(viewer, world, frame.software_primary() || traces_shadows(method));
                viewer.draw(world.camera, frame);
                auto const& plan = viewer.frame_plan();
                ASSERT_TRUE(plan.available() && primary.matches(plan));
                if (!(mask & 1))
                    EXPECT_FALSE(plan.executes(Stage::Shadow));
                if (!(mask & 2)) {
                    EXPECT_FALSE(plan.executes(Stage::LocalShadows));
                    EXPECT_FALSE(plan.trace_local_shadows);
                }
                auto           image = viewer.capture_linear(frame.output);
                constexpr auto center = 4 * (side * side / 2);
                double         factor = 1 / (std::sqrt(2.) * std::numbers::pi);
                EXPECT_NEAR(image.pixels.at(center), mask & 1 ? 0. : 4 * factor / .2126, .001);
                EXPECT_NEAR(image.pixels.at(center + 1), mask & 2 ? 0. : 120. / 32 * factor / .7152, .001);
                EXPECT_EQ(image.pixels.at(center + 2), 0);
            }
        }
}

TEST(RendererL4VisibilityGpu, ConvexReceiver) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    auto world = fixture(false, 0);
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 1;
    world.sections.front() = test::section(1, assets::PrimitiveKind::Sphere);
    world.lights.front().properties.direction = {.6F, 0, -.8F};
    for (auto primary : test::primary_cases)
        for (auto method : {Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
            SCOPED_TRACE(testing::Message() << primary.label << " method=" << int(method));
            FrameOptions frame{.technique = method, .ambient_occlusion = false};
            primary.apply(frame);
            select_frame_output(frame, Output::ShadowVisibility);
            test::publish(viewer, world, frame.software_primary() || traces_shadows(method));
            viewer.draw(world.camera, frame);
            auto const& plan = viewer.frame_plan();
            ASSERT_TRUE(plan.available() && primary.matches(plan));
            ASSERT_EQ(plan.effective.technique, method);
            auto image = viewer.capture_linear(frame.output);
            // Convex radius .5. Within the central .25 m the ideal normal has
            // N.L >= .8 sqrt(.75) - .6/2, well clear of the mesh terminator.
            for (int y = -30; y <= 30; ++y)
                for (int x = -30; x <= 30; ++x) {
                    if (x * x + y * y > 900)
                        continue;
                    ASSERT_NEAR(image.pixels.at(4 * ((60 + y) * side + 60 + x)), 1., .001) << x << "," << y;
                }
        }
}

TEST(RendererL4VisibilityGpu, ApertureCost) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(854, 480);
    auto world = fixture(true, 2);
    for (bool dense : {false, true}) {
        scene::SceneDocument doc;
        auto                 id = doc.insert({.name = "Panel", .position = {4, 0, -4}, .id = 3});
        doc.set<scene::LightComponent>(id, {.kind = scene::LightKind::Area,
                                            .properties = {.intensity = 120,
                                                           .range = 0,
                                                           .outer_degrees = 90,
                                                           .shadows = true,
                                                           .width_m = 2,
                                                           .height_m = 2,
                                                           .dense_aperture = dense}});
        world.lights = scene::extract_render_world(doc).lights;
        for (auto method : {Technique::Off, Technique::Hard, Technique::RayTraced}) {
            FrameOptions frame{.technique = method, .ambient_occlusion = false};
            select_frame_output(frame, Output::DirectDiffuse);
            test::publish(viewer, world, traces_shadows(method));
            for (int i = 0; i < 15; ++i) {
                viewer.draw(world.camera, frame);
                auto image = viewer.capture_linear(frame.output);
                ASSERT_FALSE(image.pixels.empty());
                auto done = viewer.latest_completed_frame();
                if (done && done->frame_id == viewer.last_recorded_frame_id() && done->timings.measured(Stage::Lighting))
                    std::cout << "PanelTiming " << world.lights.size() << " " << int(method) << " " << i << " "
                              << done->timings.stage(Stage::Lighting) << " " << done->timings.stage(Stage::LocalShadowMask) << " "
                              << done->timings.stage(Stage::LocalShadows) << '\n';
            }
        }
    }
}

TEST(RendererL4VisibilityGpu, TexturedMask) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    for (auto primary : test::primary_cases)
        for (bool local : {false, true})
            for (auto method : {Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
                SCOPED_TRACE(testing::Message() << primary.label << " local=" << local << " method=" << int(method));
                auto world = fixture(local, 0);
                auto sheet = test::direct_light::square(2, true);
                auto mesh = std::make_shared<assets::MeshAsset>(*sheet.mesh);
                for (auto& v : mesh->vertices)
                    v.uv = {v.position.y + .5F, .5F};
                sheet.mesh = mesh;
                sheet.material.double_sided = true;
                sheet.material.alpha_cutoff = .5F;
                test::set_translation(sheet, {2, 0, -2});
                test::set_scale(sheet, {2, 2, 1});
                world.sections.push_back(sheet);
                FrameOptions frame{.technique = method, .ambient_occlusion = false};
                frame.debug_light = local ? 1 : 0;
                primary.apply(frame);
                select_frame_output(frame, Output::ShadowVisibility);
                for (bool flip : {false, true}) {
                    // Uncompressed 32-bit top-origin TGA. The left half is transparent on the first draw.
                    auto image = std::make_shared<assets::ImageAsset>();
                    image->encoded.resize(18 + 16 * 16 * 4);
                    image->encoded[2] = 2;
                    image->encoded[12] = image->encoded[14] = 16;
                    image->encoded[16] = 32;
                    image->encoded[17] = 0x28;
                    for (int i = 0; i < 256; ++i)
                        image->encoded[18 + 4 * i + 3] = ((i % 16 >= 8) != flip) ? 255 : 0;
                    world.sections.back().material.base_color_texture.image = image;
                    test::publish(viewer, world, frame.software_primary() || traces_shadows(method));
                    viewer.draw(world.camera, frame);
                    auto const& plan = viewer.frame_plan();
                    ASSERT_TRUE(plan.available() && primary.matches(plan));
                    ASSERT_EQ(plan.effective.technique, method);
                    auto visibility = viewer.capture_linear(frame.output);
                    // Probe quarter points of the UV ramp. A point light halves the offset at the sheet.
                    for (int sign : {-1, 1}) {
                        int row = 60 - sign * (local ? 10 : 5);
                        EXPECT_NEAR(visibility.pixels.at(4 * (row * side + 60)), (sign < 0) != flip ? 1. : 0., .001)
                            << sign << " flip=" << flip;
                    }
                }
            }
}

TEST(RendererL4VisibilityGpu, GrazingThinBlocker) {
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(side, side);
    for (auto primary : test::primary_cases)
        for (auto method : {Technique::Hard, Technique::Filtered, Technique::ContactHardening, Technique::RayTraced}) {
            FrameOptions frame{.technique = method, .ambient_occlusion = false};
            primary.apply(frame);
            select_frame_output(frame, Output::ShadowVisibility);
            for (bool local : {false, true})
                for (float slope : {.5F, .125F, .03125F}) {
                    SCOPED_TRACE(testing::Message() << primary.label << " method=" << int(method) << " slope=" << slope);
                    SCOPED_TRACE(local);
                    frame.debug_light = local ? 1 : 0;
                    auto world = fixture(local, 2);
                    world.lights.front().position.z = -4 * slope;
                    world.lights.front().properties.direction = {1, 0, -slope};
                    // A 1 cm slab centered on the light segment two meters to the
                    // right. Moving it up by two meters clears the entire sample patch.
                    test::set_scale(world.sections.back(), {1.5F, 1.5F, .01F});
                    for (bool blocked : {false, true}) {
                        test::set_translation(world.sections.back(), {2, blocked ? 0.F : 2.F, -2 * slope});
                        test::publish(viewer, world, frame.software_primary() || traces_shadows(method));
                        viewer.draw(world.camera, frame);
                        auto const& plan = viewer.frame_plan();
                        ASSERT_TRUE(plan.available() && primary.matches(plan));
                        ASSERT_EQ(plan.effective.technique, method);
                        auto  visibility = viewer.capture_linear(frame.output);
                        float center = visibility.pixels.at(4 * (side * side / 2));
                        std::cout << "Grazing local=" << local << " " << primary.label << " method=" << int(method) << " slope=" << slope
                                  << " blocked=" << blocked << " visibility=" << center << '\n';
                        EXPECT_NEAR(center, blocked ? 0. : 1., .001);
                    }
                }
        }
}
} // namespace
