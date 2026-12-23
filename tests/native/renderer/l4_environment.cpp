#include "engine/assets/image_based_environment.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/materials/environment_ggx.h"
#include "engine/renderer/emitters/environment_filter.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/diagnostics/completed_frame.h"
#include "tests/support/charlie.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <utility>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using RGB = std::array<double, 3>;
constexpr unsigned side = 17;
constexpr RGB      source{.25, 1, 2};
constexpr RGB      albedo{.5, .25, .75};
constexpr double   pi = std::numbers::pi;

auto uniform_image() {
    auto env = std::make_shared<assets::ImageBasedEnvironment>();
    env->source_face_size = 8;
    // Constant radiance L gives irradiance pi L and Y00 = 1/sqrt(4pi).
    float const scale = float(pi * std::sqrt(4 * pi));
    env->irradiance[0] = {.25F * scale, scale, 2 * scale};
    for (unsigned size : {8U, 4U, 2U, 1U}) {
        core::LinearImage image{.width = 4 * size, .height = 2 * size, .pixels = {}};
        for (unsigned i = 0; i < image.width * image.height; ++i)
            image.pixels.insert(image.pixels.end(), {.25F, 1.F, 2.F, 1.F});
        env->radiance_mips.push_back(std::move(image));
    }
    return env;
}

struct EnvironmentFixture : testing::Test {
    graphics::Device           device{test::validation()};
    Renderer                   viewer{device, test::shader_assets()};
    scene::RenderWorldSnapshot world;
    FrameOptions               frame{.technique = Technique::Off, .ambient_occlusion = false};

    void SetUp() override {
        viewer.resize(side, side);
        world.camera.position = {0, 0, -6};
        auto& m = world.sections.emplace_back(test::section(1)).material;
        m.base_color = {.5F, .25F, .75F};
        m.metallic = 0;
        m.specular_factor = 0;
        frame.direct_diffuse = frame.direct_specular = frame.surface_emission = false;
        frame.transmission = frame.participating_media = false;
        frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
        frame.specular_indirect = scene::SpecularIndirect::Environment;
    }

    void set_image(std::shared_ptr<assets::ImageBasedEnvironment> env) {
        world.environment.encoded =
            std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(env->radiance_mips.front()));
        world.environment.image_based = std::move(env);
    }

    core::LinearImage capture(Output output) {
        select_frame_output(frame, output);
        viewer.draw(world.camera, frame);
        EXPECT_TRUE(viewer.frame_plan().available());
        EXPECT_TRUE((frame.software_primary() ? test::software_primary : test::visibility_buffer).matches(viewer.frame_plan()));
        return viewer.capture_linear(output);
    }

    static void check(core::LinearImage const& image, RGB expected, unsigned pixel = side * side / 2) {
        ASSERT_EQ(image.pixels.size(), 4 * side * side);
        for (unsigned k = 0; k < 3; ++k)
            EXPECT_NEAR(image.pixels.at(4 * pixel + k), expected[k], .0015 * expected[k] + 1e-6) << "channel " << k << " pixel " << pixel;
    }
};
using RendererL4EnvironmentGpu = EnvironmentFixture;

TEST(RendererEnvironmentDiagnosticsGpu, RayCountersPreserveCompressedPathRadiance) {
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    graphics::Device           device(test::validation());
    constexpr unsigned         width = 256, height = 160;
    scene::RenderWorldSnapshot world;
    world.camera.position = {0, 0, -4};
    world.camera.vertical_fov_degrees = 56.25F;
    world.environment.strength = 1;
    auto& m = world.sections.emplace_back(test::section(1, assets::PrimitiveKind::Sphere)).material;
    m.base_color = {.5F, .5F, .5F};
    m.metallic = 0;
    m.specular_factor = 0;
    FrameOptions frame;
    frame.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
    frame.path_transport = true;
    frame.reference_samples = 1;
    frame.reference_bounces = 4;
    ASSERT_EQ(frame.ray_build.build, scene::RayBuildMethod::BinnedSah);
    ASSERT_EQ(frame.ray_build.instance_build, scene::RayBuildMethod::BinnedSah);
    ASSERT_EQ(frame.ray_build.traversal, scene::RayTraversalMethod::Compressed8);
    for (auto output : {Output::PathReference, Output::Lighting}) {
        SCOPED_TRACE(static_cast<int>(output));
        frame.output = output;
        std::array<core::LinearImage, 4> controls;
        for (bool counters : {false, true}) {
            auto options = restore.saved;
            options.ray_counters = counters;
            options.gpu_timestamps = true;
            options.detailed_gpu = true;
            graphics::configure_graphics_diagnostics(options);
            Renderer viewer(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
            viewer.resize(width, height);
            auto const stats = test::publish(viewer, world, true);
            ASSERT_GT(stats.ray_atlas_meshes, stats.ray_atlas_single_leaves + stats.ray_atlas_binary_fallbacks);
            for (unsigned mask : {3U, 1U, 2U, 0U}) {
                // Reference always enables both environment terms.
                if (output == Output::PathReference && mask != 3U)
                    continue;
                SCOPED_TRACE(mask);
                SCOPED_TRACE(counters);
                frame.environment_lighting = (mask & 1U) != 0;
                frame.visible_background = (mask & 2U) != 0;
                // A synchronous draw completes the whole batch. Readback counters
                // describe its final phase, while the image contains all phases.
                viewer.draw(world.camera, frame);
                auto const completed = viewer.latest_completed_frame();
                ASSERT_TRUE(completed && completed->plan.available());
                ASSERT_TRUE(completed->plan.integrates_paths());
                EXPECT_EQ(completed->plan.effective.path_wavefront, !counters);
                EXPECT_EQ(completed->path_kernels.empty(), counters);
                auto const shader = completed->stage_shader(Stage::Reference);
                EXPECT_EQ(shader, counters ? "TraceReferenceOpaqueCounters.dxil" : "PathGenerate-compressed8.dxil");
                EXPECT_TRUE(completed->stage_shader(Stage::Occlusion).empty());
                ASSERT_EQ(completed->plan.effective.ray_build, frame.ray_build);
                ASSERT_EQ(completed->plan.effective.visible_background, frame.visible_background);
                ASSERT_EQ(completed->plan.effective.environment_lighting, frame.environment_lighting);
                ASSERT_EQ(completed->path_phase + 1U, completed->path_phase_count);
                ASSERT_EQ(completed->path_samples_total, 1U);
                ASSERT_EQ(completed->ray_counters.instrumented, counters);
                if (counters) {
                    ASSERT_EQ(completed->ray_counters.status, diagnostics::Status::Valid);
                    ASSERT_GT(completed->workload.pixel_samples, 0U);
                    EXPECT_EQ(completed->ray_counters.values[8], completed->workload.pixel_samples);
                    EXPECT_GT(completed->ray_counters.values[20], 0U);
                    EXPECT_TRUE(completed->path_bounces.empty());
                } else {
                    auto const& rows = completed->path_bounces;
                    ASSERT_EQ(rows.size(), frame.reference_bounces);
                    auto const samples = completed->workload.pixel_samples;
                    EXPECT_EQ(rows.front().active, samples);
                    // The production policy first applies roulette after the third surface.
                    EXPECT_EQ(rows[0].roulette, 0U);
                    EXPECT_EQ(rows[1].roulette, 0U);
                    EXPECT_EQ(rows.front().packets, (samples + path_packet_size - 1U) / path_packet_size);
                    for (unsigned i = 1; i < rows.size(); ++i) {
                        EXPECT_EQ(rows[i].active, rows[i - 1].continued);
                        EXPECT_LE(rows[i].packets, rows[i - 1].packets);
                        EXPECT_LE(rows[i].active, rows[i].packets * path_packet_size);
                    }
                    EXPECT_EQ(rows.back().continued, 0U);
                }
                auto image = viewer.capture_linear(frame.output);
                ASSERT_EQ(image.pixels.size(), width * height * 4);
                // The top strip misses the sphere. Its linear green must lie between
                // the two analytic hemisphere endpoints for every jittered ray.
                for (unsigned p = 0; p < width * height; ++p) {
                    float const green = image.pixels[p * 4 + 1];
                    if (p < width * height / 8)
                        ASSERT_TRUE(frame.visible_background ? green >= .12999F && green <= .28001F : green == 0.F)
                            << p << " green=" << green;
                    if (counters)
                        for (unsigned c = 0; c < 3; ++c)
                            ASSERT_NEAR(image.pixels[p * 4 + c], controls[mask].pixels[p * 4 + c], .00002F) << p << " channel=" << c;
                }
                if (!counters)
                    controls[mask] = std::move(image);
            }
        }
    }
}

TEST(RendererEnvironmentDiagnosticsGpu, OcclusionCountersTrackOnlyExecutedRays) {
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    graphics::Device           device(test::validation());
    scene::RenderWorldSnapshot world;
    world.camera.position = {0, 0, -4};
    world.sections.emplace_back(test::section(1, assets::PrimitiveKind::Sphere));
    FrameOptions frame;
    frame.output = Output::Occlusion;
    frame.ambient_occlusion = frame.ray_ambient_occlusion = true;
    Renderer view(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
    view.resize(96, 64);
    auto const info = test::publish(view, world, true);
    ASSERT_GT(info.ray_atlas_meshes, info.ray_atlas_single_leaves + info.ray_atlas_binary_fallbacks);
    auto options = restore.saved;
    options.ray_counters = false;
    graphics::configure_graphics_diagnostics(options);
    view.draw(world.camera, frame);
    auto const baseline = view.latest_completed_frame();
    ASSERT_TRUE(baseline);
    ASSERT_EQ(baseline->stage_shader(Stage::Occlusion), "RayAmbientOcclusion-compressed8.dxil");
    auto const image = view.capture_linear(frame.output);
    options.ray_counters = true;
    graphics::configure_graphics_diagnostics(options);
    view.draw(world.camera, frame);
    auto const counted = view.latest_completed_frame();
    ASSERT_TRUE(counted);
    ASSERT_EQ(counted->stage_shader(Stage::Occlusion), "RayAmbientOcclusionCounters.dxil");
    ASSERT_EQ(counted->ray_counters.status, diagnostics::Status::Valid);
    auto const& values = counted->ray_counters.values;
    EXPECT_EQ(values[0], 0U);
    EXPECT_GT(values[1], 0U);
    EXPECT_EQ(values[1] % 12, 0U);
    EXPECT_LT(values[1], 96U * 64U * 12U);
    EXPECT_GT(values[20], 0U);
    EXPECT_LE(values[21], values[20]);
    EXPECT_LE(values[22], values[1]);
    EXPECT_TRUE(view.capture_linear(frame.output).pixels == image.pixels);
    for (unsigned invalid : {0U, 0x1001U}) {
        frame.ray_ao_sample_mask = invalid;
        EXPECT_THROW(make_frame_plan(frame, {}), std::invalid_argument);
    }
    frame.ray_ao_sample_mask = 0x821U;
    view.draw(world.camera, frame);
    auto const subset = view.latest_completed_frame();
    ASSERT_TRUE(subset);
    ASSERT_EQ(subset->ray_counters.status, diagnostics::Status::Valid);
    EXPECT_EQ(subset->ray_counters.values[1] * 4U, values[1]);
    frame.ray_ambient_occlusion = false;
    view.draw(world.camera, frame);
    auto const screen = view.latest_completed_frame();
    ASSERT_TRUE(screen);
    EXPECT_EQ(screen->stage_shader(Stage::Occlusion), "AmbientOcclusion.dxil");
    EXPECT_FALSE(screen->ray_counters.instrumented);
}

TEST_F(RendererL4EnvironmentGpu, ConstantRadianceAndOwnership) {
    set_image(uniform_image());
    for (auto primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        primary.apply(frame);
        for (float strength : {0.F, .5F, 2.F}) {
            world.environment.strength = strength;
            test::publish(viewer, world, frame.software_primary());
            for (unsigned mask = 0; mask < 8; ++mask) {
                SCOPED_TRACE(mask);
                frame.environment_lighting = (mask & 1) != 0;
                frame.visible_background = (mask & 2) != 0;
                frame.diffuse_indirect = (mask & 4) ? scene::DiffuseIndirect::Environment : scene::DiffuseIndirect::Off;
                RGB surface{}, background{};
                for (unsigned k = 0; k < 3; ++k) {
                    if ((mask & 5) == 5)
                        surface[k] = strength * source[k] * albedo[k];
                    if (frame.visible_background)
                        background[k] = strength * source[k];
                }
                auto image = capture(Output::Lighting);
                check(image, surface);
                check(image, background, 0);
                if (mask == 7) {
                    check(capture(Output::EnvironmentDiffuse), surface);
                    check(capture(Output::EnvironmentSpecular), {});
                }
            }
        }
    }
}

TEST_F(RendererL4EnvironmentGpu, ReflectedGlassTransmitsEnvironmentPerChannel) {
    set_image(uniform_image());
    world.environment.strength = 1;
    auto& mirror = world.sections.front().material;
    mirror.metallic = 1;
    mirror.base_color = {1, 1, 1};
    mirror.roughness = 0;
    // Outside the camera frustum, this pane can only be reached by the mirror ray.
    auto& pane = world.sections.emplace_back(test::section(2));
    test::set_translation(pane, {0, 0, -8});
    pane.material.transmission = 1;
    pane.material.base_color = {1, 1, 1};
    pane.material.index_of_refraction = 1.5F;
    pane.material.specular_color = {32, 0, 1};
    frame.specular_indirect = scene::SpecularIndirect::RayTraced;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    auto reflection = [&](bool transmit) {
        frame.transmission = transmit;
        viewer.draw(world.camera, frame);
        EXPECT_TRUE(viewer.frame_plan().available());
        EXPECT_EQ(viewer.frame_plan().effective.specular_indirect, scene::SpecularIndirect::RayTraced);
        return viewer.capture_linear(Output::Reflections);
    };
    auto check_transmission = [&](RGB transmitted, double weight) {
        test::publish(viewer, world, true);
        auto const baseline = reflection(false);
        auto const through = reflection(true);
        for (unsigned c = 0; c < 3; ++c) {
            auto const index = 4 * (side * side / 2) + c;
            EXPECT_NEAR(through.pixels.at(index) - baseline.pixels.at(index), source[c] * transmitted[c] * weight, .002) << c;
        }
    };
    double const albedo = test::charlie_normal_albedo(512);
    for (auto const& [coat, sheen] : {std::pair{0.F, 0.F}, std::pair{.5F, 0.F}, std::pair{1.F, 0.F}, std::pair{1.F, .75F}}) {
        SCOPED_TRACE(coat);
        SCOPED_TRACE(sheen);
        pane.material.coat = coat;
        pane.material.sheen_color = {sheen, 0, 0};
        pane.material.sheen_roughness = 1;
        // F0 = (1, 0, .04). Both coat crossings are normal to the pane.
        constexpr RGB transmitted{0, 1, .96};
        double const  crossing = 1 - .04 * coat;
        check_transmission(transmitted, crossing * crossing * (1 - sheen * albedo));
    }
    pane.material.coat = 0;
    pane.material.sheen_color = {};
    pane.material.specular_color = {1, 1, 1};
    pane.material.thickness_m = 1;
    pane.material.attenuation_distance_m = 1;
    pane.material.attenuation_color = {.25F, .5F, .75F};
    // The mirror ray ends at the pane. Its environment lookup approximates a slab.
    for (unsigned green : {255U, 128U, 0U}) {
        SCOPED_TRACE(green);
        pane.material.thickness_texture.image = test::texel({31, static_cast<std::uint8_t>(green), 203, 255});
        for (float scale : {1.F, 2.F}) {
            SCOPED_TRACE(scale);
            test::set_scale(pane, {scale, scale, scale});
            double const distance = scale * green / 255.0;
            check_transmission({std::pow(.25, distance), std::pow(.5, distance), std::pow(.75, distance)}, .96);
        }
    }
}

TEST_F(RendererL4EnvironmentGpu, OrientedIrradiance) {
    auto env = uniform_image();
    // Add first-order lobes to the supplied diffuse field only. Native -Z
    // maps to source +Z. A positive quarter turn maps that normal to +X.
    float const scale = float(pi * std::sqrt(4 * pi / 3));
    env->irradiance[2] = {scale * .125F, 0, 0};
    env->irradiance[3] = {0, -scale * .5F, 0};
    set_image(env);
    for (auto primary : test::primary_cases) {
        primary.apply(frame);
        for (float yaw : {0.F, 90.F, 180.F, 270.F}) {
            SCOPED_TRACE(yaw);
            world.environment.yaw_degrees = yaw;
            test::publish(viewer, world, frame.software_primary());
            double theta = yaw * pi / 180;
            RGB    expected{.5 * (.25 + .125 * std::cos(theta)), .25 * (1 + .5 * std::sin(theta)), 1.5};
            check(capture(Output::EnvironmentDiffuse), expected);
            check(capture(Output::Lighting), expected);
        }
    }
}
// Integrate the original equirectangular pixels over solid angle. The
// renderer instead projects the source into a smaller angular grid.
RGB directional_integral(core::LinearImage const& image, double yaw, double roughness, double latitude = 0) {
    RGB    sum{};
    double a2 = std::pow(roughness, 4);
    for (unsigned y = 0; y < image.height; ++y) {
        double theta = (y + .5) * pi / image.height;
        double area = 2 * pi / image.width * (std::cos(pi * y / image.height) - std::cos(pi * (y + 1) / image.height));
        for (unsigned x = 0; x < image.width; ++x) {
            double longitude = 2 * pi * ((x + .5) / image.width - .5);
            double mu = std::sin(theta) * std::cos(longitude - yaw) * std::cos(latitude) + std::cos(theta) * std::sin(latitude);
            if (mu <= 0)
                continue;
            double w = mu / pi;
            if (roughness > 0) {
                double masking = 2 * mu / (mu + std::hypot(mu, std::sqrt(a2 * (1 - mu * mu))));
                double nh2 = (1 + mu) * .5;
                w = masking * a2 / (4 * pi * std::pow(1 - nh2 + a2 * nh2, 2));
            }
            for (unsigned c = 0; c < 3; ++c)
                sum[c] += image.pixels[4 * (y * image.width + x) + c] * area * w;
        }
    }
    return sum;
}

TEST_F(RendererL4EnvironmentGpu, DirectionalHdr) {
    constexpr unsigned width = 512, height = 256;
    core::LinearImage  image{.width = width, .height = height, .pixels = std::vector<float>(width * height * 4, 1.F)};
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            auto pixel = &image.pixels[4 * (y * width + x)];
            // A small hot source straddles the longitude seam. Green
            // separates north and south caps from the equatorial band.
            pixel[0] = (x == 0 || x == width - 1) && (y == 127 || y == 128) ? 4096.F : 0.F;
            pixel[1] = y < 48 || y >= 208 ? 2.F : 0.F;
            pixel[2] = x >= width / 2 ? 1.F : 0.F;
        }
    }
    world.environment.encoded = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(image));
    auto  decoded = platform::decode_radiance_hdr(*world.environment.encoded);
    auto& m = world.sections.front().material;
    m.base_color = {1, 1, 1};
    for (float r : {0.F, .5F, .75F, 1.F}) {
        SCOPED_TRACE(r);
        m.metallic = r > 0 ? 1.F : 0.F;
        m.specular_factor = m.metallic;
        m.roughness = r > 0 ? r : .5F;
        for (float yaw : {0.F, 90.F, 135.F, 180.F, 270.F}) {
            SCOPED_TRACE(yaw);
            world.environment.yaw_degrees = yaw;
            auto expected = directional_integral(decoded, yaw * pi / 180, r);
            for (auto primary : test::primary_cases) {
                primary.apply(frame);
                test::publish(viewer, world, frame.software_primary());
                auto output = capture(r > 0 ? Output::EnvironmentSpecular : Output::EnvironmentDiffuse);
                auto combined = capture(Output::Lighting);
                for (unsigned c = 0; c < 3; ++c) {
                    auto i = 4 * (side * side / 2) + c;
                    if (primary.primary_visibility == scene::PrimaryVisibility::Raster)
                        std::cout << "HDR r=" << r << " yaw=" << yaw << " c=" << c << " actual=" << output.pixels[i]
                                  << " exact=" << expected[c] << '\n';
                    double tolerance = .004 + .025 * expected[c];
                    EXPECT_NEAR(output.pixels.at(i), expected[c], tolerance) << c;
                    EXPECT_NEAR(combined.pixels.at(i), expected[c], tolerance) << c;
                }
            }
        }
    }
}
TEST_F(RendererL4EnvironmentGpu, MirrorDirectionAndSeam) {
    // Six constant cardinal patches. The +Z patch straddles the two
    // longitude endpoints. At normal view the center pixel reflects -Z.
    auto env = uniform_image();
    env->radiance_mips.resize(1);
    auto&                        image = env->radiance_mips.front();
    constexpr std::array<RGB, 6> patches{RGB{1, 0, 0}, RGB{0, 1, 0}, RGB{0, 0, 1}, RGB{1, 1, 0}, RGB{1, 0, 1}, RGB{0, 1, 1}};
    for (unsigned y = 0; y < image.height; ++y) {
        for (unsigned x = 0; x < image.width; ++x) {
            unsigned index = y < 4 ? 4 : y >= 12 ? 5 : ((x + 4) / 8 + 2) % 4;
            for (unsigned c = 0; c < 3; ++c)
                image.pixels[4 * (y * image.width + x) + c] = float(patches[index][c]);
        }
    }
    set_image(env);
    auto& m = world.sections.front().material;
    m.base_color = {1, 1, 1};
    m.metallic = 1;
    m.roughness = .045F;
    constexpr float half = .70710678F;
    for (auto primary : test::primary_cases) {
        primary.apply(frame);
        for (unsigned axis = 0; axis < 6; ++axis) {
            SCOPED_TRACE(axis);
            world.environment.yaw_degrees = axis < 4 ? 90.F * axis : 0.F;
            world.environment.world_to_environment = {axis < 4 ? 0.F : axis == 4 ? half : -half, 0, 0, axis < 4 ? 1.F : half};
            test::publish(viewer, world, frame.software_primary());
            check(capture(Output::EnvironmentSpecular), patches[axis]);
            check(capture(Output::Lighting), patches[axis]);
        }
    }
}
TEST_F(RendererL4EnvironmentGpu, LinearSkyCosineIntegral) {
    constexpr RGB low{.14, .13, .12}, high{.23, .28, .36};
    for (auto primary : test::primary_cases) {
        primary.apply(frame);
        for (float angle : {-.6F, 0.F, .6F}) {
            SCOPED_TRACE(angle);
            DirectX::XMStoreFloat4x4(&world.sections.front().transform, DirectX::XMMatrixRotationX(angle));
            test::publish(viewer, world, frame.software_primary());
            // The cosine-weighted mean incident vector on a hemisphere is 2N/3.
            RGB expected{};
            for (unsigned k = 0; k < 3; ++k)
                expected[k] = albedo[k] * (.5 * (high[k] + low[k]) + (high[k] - low[k]) * std::sin(double(angle)) / 3);
            check(capture(Output::EnvironmentDiffuse), expected);
            check(capture(Output::Lighting), expected);
        }
    }
}

// At normal incidence and unit Fresnel integrate single-scattering Smith GGX
// over outgoing cosine. A change of variable resolves the narrow mirror peak.
double ggx(double roughness) {
    constexpr unsigned n = 65536;
    double const       a2 = std::pow(roughness, 4);
    double             sum = 0;
    for (unsigned i = 0; i < n; ++i) {
        double const u = (i + .5) / (n * (1 + a2));
        double const mu = 1 - 2 * a2 * u / (1 - (1 - a2) * u);
        sum += 2 * mu / (mu + std::sqrt(a2 + (1 - a2) * mu * mu));
    }
    return sum / (n * (1 + a2));
}

TEST_F(RendererL4EnvironmentGpu, ConcentratedSourceFluxAndPeak) {
    constexpr unsigned width = 512, height = 256;
    core::LinearImage  image{.width = width, .height = height, .pixels = std::vector<float>(width * height * 4)};
    for (unsigned y : {127U, 128U})
        for (unsigned x : {0U, 511U})
            image.pixels[4 * (y * width + x)] = 4096;
    world.environment.encoded = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(image));
    auto     decoded = platform::decode_radiance_hdr(*world.environment.encoded);
    auto     remainder = decoded;
    unsigned count = 0;
    auto     filtered = filter_environment(remainder, count);
    ASSERT_EQ(count, 4U);
    auto   metadata = 4 * (filtered.height - 1) * filtered.width;
    double sharp_flux = 0;
    for (unsigned i = 0; i < count; ++i)
        sharp_flux += std::ldexp(double(filtered.pixels.at(metadata + 8 * i + 4)), int(filtered.pixels.at(metadata + 8 * i + 7)));
    auto strip = filtered.height / 9;
    ASSERT_EQ(strip * 9 + 1, filtered.height);
    double input = 4 * decoded.pixels[4 * 127 * width] * 2 * pi / width * std::sin(pi / height);
    auto&  m = world.sections.front().material;
    m.base_color = {1, 1, 1};
    m.metallic = 1;
    world.environment.yaw_degrees = 180;
    // Minimum roughness reads the unchanged original texture. Switch to a
    // plain constant panorama in between to catch stale peak metadata.
    auto              original = world.environment.encoded;
    core::LinearImage flat{.width = 2, .height = 1, .pixels = std::vector<float>(8, 1.F)};
    auto              uniform = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(flat));
    for (auto primary : test::primary_cases) {
        primary.apply(frame);
        for (bool bright : {true, false, true}) {
            world.environment.encoded = bright ? original : uniform;
            m.roughness = .045F;
            test::publish(viewer, world, frame.software_primary());
            auto   raw = capture(Output::EnvironmentSpecular);
            double red = bright ? decoded.pixels[4 * 127 * width] : 1. + 1. / 256;
            EXPECT_NEAR(raw.pixels.at(4 * (side * side / 2)), red, .001 * red);
            if (!bright) {
                m.roughness = 1.F;
                test::publish(viewer, world, frame.software_primary());
                auto rough = capture(Output::EnvironmentSpecular);
                EXPECT_NEAR(rough.pixels.at(4 * (side * side / 2)), red * (1 - std::log(2.)), .001);
            }
        }
    }
    for (unsigned l = 0; l < 8; ++l) {
        double flux = sharp_flux;
        for (unsigned y = 0; y < strip; ++y) {
            double solid_angle = 2 * pi / filtered.width * (std::cos(pi * y / strip) - std::cos(pi * (y + 1) / strip));
            for (unsigned x = 0; x < filtered.width; ++x)
                flux += solid_angle * filtered.pixels.at(4 * ((strip * l + y) * filtered.width + x));
        }
        EXPECT_NEAR(flux / input, 1., .001) << l;
        m.roughness = (l + 1) / 8.F;
        auto expected = directional_integral(decoded, pi, m.roughness)[0];
        for (auto primary : test::primary_cases) {
            primary.apply(frame);
            test::publish(viewer, world, frame.software_primary());
            auto actual = capture(Output::EnvironmentSpecular).pixels.at(4 * (side * side / 2));
            std::cout << "HDR peak r=" << m.roughness << " flux_ratio=" << flux / input << " gpu=" << actual << " reference=" << expected
                      << " relative=" << actual / expected - 1 << '\n';
            EXPECT_NEAR(actual, expected, .025 * expected);
        }
    }
}
TEST_F(RendererL4EnvironmentGpu, NativeHighlightDirections) {
    core::LinearImage image{.width = 1024, .height = 512, .pixels = std::vector<float>(1024 * 512 * 4)};
    // Off-center, non-equatorial, colored source, with a second weak one.
    image.pixels[4 * (101 * 1024 + 739) + 1] = 8192;
    image.pixels[4 * (104 * 1024 + 731)] = 2048;
    world.environment.encoded = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(image));
    auto  decoded = platform::decode_radiance_hdr(*world.environment.encoded);
    auto& m = world.sections.front().material;
    m.base_color = {1, 1, 1};
    m.metallic = 1;
    double const latitude = pi * (.5 - 101.5 / 512);
    world.environment.world_to_environment = {float(std::sin(.5 * latitude)), 0, 0, float(std::cos(.5 * latitude))};
    // Rotate the reference field into the receiver frame analytically.
    for (float r : {.125F, .18F, .25F, .375F, .55F, 1.F}) {
        m.roughness = r;
        for (double offset : {0., .032, -.06}) {
            double yaw = 2 * pi * (739.5 / 1024 - .5) + offset;
            world.environment.yaw_degrees = float(yaw * 180 / pi);
            auto expected = directional_integral(decoded, yaw, r, latitude);
            for (auto primary : test::primary_cases) {
                primary.apply(frame);
                test::publish(viewer, world, frame.software_primary());
                auto spec = capture(Output::EnvironmentSpecular);
                for (unsigned c = 0; c < 2; ++c) {
                    double value = spec.pixels.at(4 * (side * side / 2) + c);
                    EXPECT_NEAR(value, expected[c], .025 * expected[c] + .0002) << r << " " << offset << " " << c;
                }
            }
        }
    }
}

TEST(RendererL4Environment, OverflowRetainsUnselectedFlux) {
    core::LinearImage image{.width = 512, .height = 256, .pixels = std::vector<float>(512 * 256 * 4)};
    for (unsigned i = 0; i < 23; ++i)
        image.pixels[4 * (127 * 512 + 10 * i)] = 1000.F + i;
    // Brighter but covers far less solid angle at the pole.
    image.pixels[0] = 4096;
    unsigned count = 0;
    auto     filtered = filter_environment(image, count);
    ASSERT_EQ(count, 16U);
    EXPECT_EQ(image.pixels[0], 4096);
    double area = 2 * pi / 512 * std::sin(pi / 256);
    double retained = 0, removed = 0;
    for (unsigned i = 0; i < 23; ++i) {
        auto value = image.pixels[4 * (127 * 512 + 10 * i)];
        retained += value * area;
        if (i < 7)
            EXPECT_EQ(value, 1000.F + i);
        else
            EXPECT_LT(value, 1000);
    }
    auto base = 4 * (filtered.height - 1) * filtered.width;
    for (unsigned i = 0; i < count; ++i)
        removed += std::ldexp(double(filtered.pixels.at(base + 8 * i + 4)), int(filtered.pixels.at(base + 8 * i + 7)));
    EXPECT_NEAR(retained + removed, area * 23 * 1011, 1e-6);
}
TEST(RendererL4Environment, IntegratedBasis) {
    auto table = integrate_environment_ggx();
    ASSERT_GT(table.width, 1U);
    ASSERT_GT(table.height, 1U);
    ASSERT_EQ(table.pixels.size(), 4U * table.width * table.height);
    for (unsigned y = 0; y < table.height; ++y) {
        for (unsigned x = 0; x < table.width; ++x) {
            auto   i = 4 * (y * table.width + x);
            double a = table.pixels[i], b = table.pixels[i + 1];
            ASSERT_GE(a, 0);
            ASSERT_GE(b, 0);
            ASSERT_LE(a + b, 1.0000001);
            if (y == table.height - 1) {
                // For alpha=1, D=1/pi and correlated masking reduces the
                // unit-Fresnel integral to integral_0^1 t/(t+N.V) dt.
                double nv = std::pow(double(x) / (table.width - 1), 2);
                EXPECT_NEAR(a + b, x == 0 ? 1. : 1 - nv * std::log1p(1 / nv), .0003) << x;
            }
            if (x == table.width - 1)
                EXPECT_NEAR(a + b, ggx(std::max(.045, double(y) / (table.height - 1))), .0007) << y;
        }
    }
}
TEST_F(RendererL4EnvironmentGpu, WhiteMetalFurnace) {
    auto& m = world.sections.front().material;
    m.metallic = 1;
    m.specular_factor = 1;
    m.base_color = {1, 1, 1};
    // The analytic sky is symmetric about the horizontal reflection
    // direction, so the vertical gradient integrates to zero here.
    for (unsigned mode = 0; mode < 3; ++mode) {
        SCOPED_TRACE(mode);
        if (mode == 0)
            set_image(uniform_image());
        if (mode == 1)
            world.environment.image_based.reset();
        if (mode == 2)
            world.environment.encoded.reset();
        RGB field = mode == 2 ? RGB{.185, .205, .24} : source;
        // Plain Radiance RGBE stores these channels at the lower edges of
        // 1/64-wide bins (peak 2). Decoding returns their midpoints.
        if (mode == 1)
            for (auto& value : field)
                value += 1. / 128;
        for (auto primary : test::primary_cases) {
            primary.apply(frame);
            for (float r : {.045F, .25F, .5F, .75F, 1.F}) {
                SCOPED_TRACE(r);
                m.roughness = r;
                test::publish(viewer, world, frame.software_primary());
                frame.specular_indirect = scene::SpecularIndirect::Environment;
                auto         spec = capture(Output::EnvironmentSpecular);
                double const integral = ggx(r);
                std::cout << "Environment mode=" << mode << " roughness=" << r
                          << " measured=" << spec.pixels.at(4 * (side * side / 2) + 1) / field[1] << " integral=" << integral << '\n';
                RGB expected{};
                for (unsigned k = 0; k < 3; ++k)
                    expected[k] = field[k] * integral;
                check(spec, expected);
                auto lighting = capture(Output::Lighting);
                check(lighting, expected);
                if (mode != 2)
                    check(lighting, field, 0);
                check(capture(Output::EnvironmentDiffuse), {});
                frame.environment_lighting = false;
                check(capture(Output::Lighting), {});
                frame.environment_lighting = true;
                frame.specular_indirect = scene::SpecularIndirect::Off;
                check(capture(Output::Lighting), {});
            }
        }
    }
}

// Integrate directly over outgoing directions, independently of any
// half-vector sampling used by the renderer. Restrict this uniform grid to
// broad lobes and verify convergence against a second resolution.
double dielectric(double nv, double r, unsigned steps) {
    double sum = 0;
    double a2 = std::pow(r, 4);
    double vx = std::sqrt(1 - nv * nv);
    for (unsigned j = 0; j < steps; ++j) {
        double nl = (j + .5) / steps;
        double lx = std::sqrt(1 - nl * nl);
        auto   lambda = [=](double cosine) { return .5 * (std::sqrt(1 + a2 * (1 / (cosine * cosine) - 1)) - 1); };
        double masking = 1 / (1 + lambda(nv) + lambda(nl));
        for (unsigned i = 0; i < steps; ++i) {
            // Symmetric in azimuth, integrate only half the circle.
            double vl = nv * nl + vx * lx * std::cos((i + .5) * pi / steps);
            double vh = std::sqrt((1 + vl) * .5);
            double nh = (nv + nl) / (2 * vh);
            double distribution = a2 / (pi * std::pow(1 + (a2 - 1) * nh * nh, 2));
            double fresnel = .04 + .96 * std::pow(1 - vh, 5);
            sum += fresnel * distribution * masking / (4 * nv);
        }
    }
    return 2 * pi * sum / (steps * steps);
}

TEST_F(RendererL4EnvironmentGpu, DielectricAtObliqueViews) {
    auto& box = world.sections.front();
    box.material.index_of_refraction = 1.5F;
    box.material.specular_factor = 1;
    set_image(uniform_image());
    for (float angle : {0.F, .6F, 1.2F}) {
        SCOPED_TRACE(angle);
        // Rotate about the front-face center to keep the central hit fixed.
        DirectX::XMStoreFloat4x4(&box.transform, DirectX::XMMatrixTranslation(0, 0, .5F) * DirectX::XMMatrixRotationX(angle));
        double nv = std::cos(double(angle));
        double transmission = .96 * (1 - std::pow(1 - nv, 5)) * .96 * 20 / 21;
        for (float r : {.5F, 1.F}) {
            SCOPED_TRACE(r);
            box.material.roughness = r;
            double integrated = dielectric(nv, r, 512);
            EXPECT_NEAR(integrated, dielectric(nv, r, 256), .0001);
            for (auto primary : test::primary_cases) {
                primary.apply(frame);
                test::publish(viewer, world, frame.software_primary());
                auto diffuse = capture(Output::EnvironmentDiffuse);
                auto specular = capture(Output::EnvironmentSpecular);
                auto combined = capture(Output::Lighting);
                for (unsigned k = 0; k < 3; ++k) {
                    double   d = albedo[k] * transmission * source[k], s = integrated * source[k];
                    unsigned index = 4 * (side * side / 2) + k;
                    EXPECT_NEAR(diffuse.pixels.at(index), d, .002 * source[k]);
                    EXPECT_NEAR(specular.pixels.at(index), s, .001 * source[k]);
                    EXPECT_NEAR(combined.pixels.at(index), d + s, .002 * source[k]);
                }
            }
        }
    }
}
} // namespace
