#include "engine/assets/image_based_environment.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/materials/environment_ggx.h"
#include "engine/renderer/emitters/environment_filter.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/diagnostics/completed_frame.h"
#include "tests/native/renderer/material_trial_fixture.h"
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

TEST_F(RendererL4EnvironmentGpu, RayOcclusionSeparatesCutoutFromOpaqueMip) {
    set_image(uniform_image());
    world.environment.strength = 1;
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = side / 800.F;
    world.camera.near_distance_m = 1;
    world.camera.far_distance_m = 33;

    // At 512 texels/metre, a mask 1/16 m above the receiver intersects
    // direction i at radius 32 sqrt((i + .5) / (11.5 - i)) texels, independent
    // of azimuth. Only i=7 (41.31, neighbours 34.79 and 49.87) hits this
    // thin ring. The camera and all other rays pass through the same plane.
    constexpr unsigned size = 512;
    auto const         image = test::material_trial::texture(size, [](unsigned x, unsigned y) {
        double const radius = std::hypot(x - 255.5, y - 255.5);
        auto const   alpha = static_cast<std::uint8_t>(radius >= 40 && radius < 43 ? 255 : 0);
        return test::material_trial::Texel{255, static_cast<std::uint8_t>(64 + 8 * (x % 8)), 0, alpha};
    });
    auto&              receiver = world.sections.front();
    world.bounds = receiver.bounds = test::bounds(receiver);
    receiver.material.roughness = 1;
    auto& data = receiver.material.metallic_roughness_texture;
    data.image = image;
    data.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    data.transform.offset = {1.5F / size, 1.5F / size};
    auto& mask = world.sections.emplace_back(test::section(2, assets::PrimitiveKind::Plane));
    mask.transform = {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, -.5625F, 1};
    mask.bounds = test::bounds(mask);
    world.bounds.min.z = mask.bounds.min.z;
    mask.material.double_sided = true;
    mask.material.alpha_cutoff = .5F;
    mask.material.base_color_texture.image = image;

    frame.capture_guides = true;
    frame.ambient_occlusion = frame.ray_ambient_occlusion = true;
    frame.ao_intensity = 1;
    frame.ao_radius = .5F;
    frame.material_mip_upload_kib = 1U;
    viewer.set_interactive_world(world, frame);
    auto const measure = [&](unsigned mip, unsigned directions, double openness) {
        SCOPED_TRACE(mip);
        SCOPED_TRACE(directions);
        frame.ray_ao_sample_mask = directions;
        auto const lighting = capture(Output::Lighting);
        auto const done = viewer.latest_completed_frame();
        ASSERT_TRUE(done);
        ASSERT_EQ(done->plan.occlusion.effective, FrameProvider::RayTracedOcclusion);
        ASSERT_TRUE(done->stage_shader(Stage::Occlusion).starts_with("RayAmbientOcclusion"));
        EXPECT_EQ(viewer.material_mips().pinned, 1U);
        EXPECT_EQ(viewer.material_mips().streamed, 1U);
        ASSERT_EQ(viewer.material_mips().resident_mip, mip);
        constexpr unsigned center = side * side / 2;
        ASSERT_EQ(viewer.capture_source_hits().at(center).entity, 1U);
        // Same source, separate linear data product. Mip zero samples column
        // 257. Coarser levels average the 2, 4 or 8 columns from 256.
        constexpr std::array<double, 4> green{72., 68., 76., 92.};
        EXPECT_NEAR(viewer.capture_linear(Output::Normals).pixels.at(center * 4 + 3), green.at(mip) / 255, .001);
        RGB expected{};
        for (unsigned k = 0; k < 3; ++k) {
            expected[k] = source[k] * albedo[k] * openness;
        }
        check(lighting, expected);
    };
    constexpr unsigned blocked = 1U << 7, all = 0xfffU;
    for (unsigned mip : {3U, 2U, 1U, 0U}) {
        if (mip < 3U) {
            frame.material_mip_upload_kib = 4U * (size >> mip) * (size >> mip) / 1024U;
            device.set_optional_resources_enabled(true);
            viewer.prepare(world.camera, frame);
            ASSERT_EQ(viewer.material_mips().pending, 1U);
            device.wait_idle();
        }
        // Hold one suffix for all three masks. Even a small positive budget
        // can start a strip with a fixed destination before the next advance.
        device.set_optional_resources_enabled(false);
        ASSERT_NO_FATAL_FAILURE(measure(mip, blocked, 0));
        ASSERT_NO_FATAL_FAILURE(measure(mip, all ^ blocked, 1));
        ASSERT_NO_FATAL_FAILURE(measure(mip, all, 234. / 255)); // 11/12 visibility in R8.
    }
}

TEST_F(RendererL4EnvironmentGpu, ReflectedPaintPinsAndReleasesUnseenDetail) {
    auto& mirror = world.sections.front();
    mirror.material.metallic = 1;
    mirror.material.base_color = {1, 1, 1};
    mirror.material.roughness = 0;
    world.bounds = mirror.bounds = test::bounds(mirror);
    auto& card = world.sections.emplace_back(test::section(2));
    test::set_translation(card, {0, 0, -8});
    card.bounds = test::bounds(card);
    world.bounds.min.z = card.bounds.min.z;
    ASSERT_LT(card.bounds.max.z, world.camera.position.z);
    card.material.unlit = true;
    card.material.base_color = {1, 1, 1};
    auto&              paint = card.material.base_color_texture;
    constexpr unsigned size = 256;
    paint.image = test::material_trial::texture(size, [](unsigned x, unsigned) {
        using test::material_trial::Texel;
        // The red/blue pair still distinguishes the one-texel edit. A
        // four-column period also distinguishes opposite motion directions.
        constexpr std::array columns{Texel{255, 0, 0, 255}, Texel{0, 0, 255, 255}, Texel{0, 255, 0, 255}, Texel{255, 255, 255, 255}};
        return columns[x % 4];
    });
    paint.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    paint.transform.offset = {.5F / size, .5F / size};
    world.lights = test::world().lights;
    world.lights.front().properties.shadows = true;
    frame.technique = Technique::RayTraced;
    frame.direct_diffuse = true;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.ray_build.asynchronous = false;
    frame.material_mip_upload_kib = 1U;
    auto const shadows = [&] {
        frame.specular_indirect = scene::SpecularIndirect::Off;
        viewer.draw(world.camera, frame);
        ASSERT_EQ(viewer.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
        ASSERT_FALSE(viewer.frame_plan().pass(Stage::Reflections).required);
        EXPECT_EQ(viewer.material_mips().streamed, 1U);
        EXPECT_EQ(viewer.material_mips().resident_mip, 2U);
        EXPECT_EQ(viewer.material_mips().requests, 0U);
    };
    core::LinearImage image;
    auto const        reflected = [&](RGB color) {
        frame.specular_indirect = scene::SpecularIndirect::RayTraced;
        viewer.draw(world.camera, frame);
        auto const& plan = viewer.frame_plan();
        ASSERT_EQ(plan.specular.effective, FrameProvider::RayTracedReflections);
        ASSERT_TRUE(plan.executes(Stage::Reflections));
        ASSERT_EQ(plan.full_material_reader, Stage::Reflections);
        EXPECT_EQ(viewer.material_mips().streamed, 0U);
        EXPECT_EQ(viewer.material_mips().pinned, 1U);
        // Current RGBA8 payload from 256² through 1², independent of
        // cumulative upload traffic across releases and re-publications.
        constexpr unsigned chain_bytes = 4U * ((4U * size * size - 1U) / 3U);
        EXPECT_EQ(viewer.material_mips().pinned_bytes, chain_bytes);
        EXPECT_EQ(viewer.material_mips().resident_bytes, chain_bytes);
        image = viewer.capture_linear(Output::Reflections);
        EXPECT_GT(image.pixels.at(4 * (side * side / 2) + 3), 0.F);
        check(image, color);
    };
    frame.specular_indirect = scene::SpecularIndirect::Off;
    viewer.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(shadows());
    // The middle ray reflects straight back at (u,v) = (.5,.5).
    // Any coarser mip would combine the red and blue columns.
    ASSERT_NO_FATAL_FAILURE(reflected({1, 0, 0}));
    paint.transform.offset[0] += 1.F / size;
    auto const edit = viewer.set_interactive_world(world, frame);
    EXPECT_FALSE(edit.ray_tlas_rebuilt);
    EXPECT_EQ(edit.ray_blas_builds, 0U);
    ASSERT_NO_FATAL_FAILURE(reflected({0, 0, 1}));
    ASSERT_NO_FATAL_FAILURE(shadows());
    ASSERT_NO_FATAL_FAILURE(reflected({0, 0, 1}));

    // Parallel rays reflect along -Z. Neither the finite box depth nor
    // the ray bias changes X. On the +Z face U=.5-X, and the edited
    // offset places every sample at a texel center (+1.5 columns).
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    constexpr std::array colors{RGB{1, 0, 0}, RGB{0, 0, 1}, RGB{0, 1, 0}, RGB{1, 1, 1}};
    for (unsigned footprint : {1U, 4U}) {
        SCOPED_TRACE(footprint);
        world.camera.orthographic_width_m = world.camera.orthographic_height_m = float(side * footprint) / size;
        std::array<RGB, side> previous{};
        double                error = 0, motion = 0;
        for (unsigned phase = 0; phase <= 4; ++phase) {
            SCOPED_TRACE(phase);
            world.camera.position.x = float(phase) / size;
            viewer.camera_moved();
            auto const expected = [&](unsigned x) {
                unsigned const column = size / 2 + 1 + footprint * (side / 2) - footprint * x - phase;
                return colors[column % 4];
            };
            ASSERT_NO_FATAL_FAILURE(reflected(expected(side / 2)));
            for (unsigned x = 0; x < side; ++x) {
                unsigned const pixel = (side / 2) * side + x;
                ASSERT_GT(image.pixels.at(4 * pixel + 3), 0.F);
                RGB const base = expected(x);
                check(image, base, pixel);
                // At one texel the area integral equals the base sample.
                // At four it spans one period at every phase, averaging
                // exactly half in each linear channel. Measure that loss
                // separately from the current base-level sampling contract.
                for (unsigned k = 0; k < 3; ++k) {
                    double const residual = image.pixels.at(4 * pixel + k) - (footprint == 1 ? base[k] : .5);
                    if (phase < 4) {
                        error += residual * residual;
                    }
                    if (phase) {
                        double const delta = residual - previous[x][k];
                        motion += delta * delta;
                    }
                    previous[x][k] = residual;
                }
            }
        }
        constexpr double count = 4 * side * 3;
        std::cout << "Reflected paint footprint=" << footprint << " nominal_lod=" << std::log2(footprint)
                  << " integral_RMSE=" << std::sqrt(error / count) << " motion_RMSE=" << std::sqrt(motion / count) << '\n';
    }

    // At four texels per pixel, a nearer card behind the camera cuts the
    // reflected chart at X = 0.5 texel. The integral now depends on both
    // surfaces. Filtering the center hit alone cannot reproduce this edge.
    auto& edge = world.sections.emplace_back(test::section(3));
    edge.material.unlit = true;
    edge.material.base_color = {0, 1, 1};
    test::set_scale(edge, {1, 1, .125F});
    test::set_translation(edge, {.5F + .5F / size, 0, -7});
    edge.bounds = test::bounds(edge);
    world.bounds.max.x = edge.bounds.max.x;
    ASSERT_LT(edge.bounds.max.z, world.camera.position.z);
    ASSERT_GT(edge.bounds.min.z, world.sections[1].bounds.max.z);
    viewer.set_interactive_world(world, frame);
    // Center at -1, 0, +1 texels. At zero the interval [-2,2] covers
    // half a white texel, one green, one blue and 1.5 cyan. The adjacent
    // pixels always see a full period on the left and only cyan on the right.
    constexpr std::array edge_integrals{RGB{.375, .625, .625}, RGB{.125, .75, .75}, RGB{0, .75, .875}};
    constexpr RGB        cyan{0, 1, 1};
    constexpr unsigned   center = side * side / 2;
    for (unsigned phase = 0; phase < edge_integrals.size(); ++phase) {
        SCOPED_TRACE(phase);
        std::array<RGB, 3> sums{};
        // Every discontinuity is on a half-texel boundary. One ray per
        // half texel integrates the piecewise-constant signal exactly in X.
        // The entire footprint is uniform in Y.
        for (unsigned tap = 0; tap < 8; ++tap) {
            SCOPED_TRACE(tap);
            float const x = float(phase) - 1.F + (float(tap) - 3.5F) * .5F;
            world.camera.position.x = x / size;
            viewer.camera_moved();
            auto const column = static_cast<unsigned>(float(size / 2) + 1.5F - x);
            ASSERT_NO_FATAL_FAILURE(reflected(x > .5F ? cyan : colors[column % 4]));
            for (unsigned pixel = 0; pixel < sums.size(); ++pixel) {
                unsigned const offset = (center - 1 + pixel) * 4;
                ASSERT_GT(image.pixels.at(offset + 3), 0.F);
                for (unsigned k = 0; k < 3; ++k) {
                    sums[pixel][k] += image.pixels.at(offset + k) / 8.;
                }
            }
        }
        for (unsigned k = 0; k < 3; ++k) {
            EXPECT_NEAR(sums[0][k], .5, .0015);
            EXPECT_NEAR(sums[1][k], edge_integrals[phase][k], .0015);
            EXPECT_NEAR(sums[2][k], cyan[k], .0015);
        }
    }
    world.sections.pop_back();
    world.bounds.max.x = world.sections.front().bounds.max.x;
    world.camera.position.x = 0;
    viewer.camera_moved();
    viewer.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(reflected(colors[1]));
    check(image, colors[1], center + 1);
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
        auto const hidden = reflection(false);
        auto const through = reflection(true);
        // Keep the dielectric reflection and layers. Suppress the slab's
        // transmitted tint at the source, independently of camera switches.
        auto const original = pane.material;
        pane.material.thickness_m = 0;
        pane.material.base_color = {};
        test::publish(viewer, world, true);
        auto const baseline = reflection(true);
        pane.material = original;
        for (unsigned c = 0; c < 3; ++c) {
            auto const index = 4 * (side * side / 2) + c;
            EXPECT_NEAR(hidden.pixels.at(index), through.pixels.at(index), .002) << c;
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

TEST_F(RendererL4EnvironmentGpu, NormalFilterEnvironment) {
    // Environment only. At a fixed orthographic view the coarse pixel
    // contains two equal areas with different reflection directions.
    set_image(uniform_image());
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = float(side) / 4;
    auto& m = world.sections.front().material;
    m.metallic = 1;
    m.roughness = .25F;
    core::RgbaImage image{4, 4, {}};
    for (unsigned i = 0; i < 16; ++i) {
        image.pixels.insert(image.pixels.end(),
                            {static_cast<std::uint8_t>(i % 2 ? 247 : 128), 128, static_cast<std::uint8_t>(i % 2 ? 171 : 255), 255});
    }
    auto& map = m.normal_texture;
    map.image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(image)});
    map.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    auto const center = [&](NormalFilter mode) {
        frame.normal_comparison.filter = mode;
        auto const pixel = capture(Output::Lighting).pixels.at(4 * (side * side / 2));
        EXPECT_EQ(viewer.frame_plan().effective.normal_comparison.filter, mode);
        EXPECT_TRUE(viewer.frame_plan().effective.environment_lighting);
        return pixel;
    };
    map.transform.offset = {.125F, .125F};
    test::publish(viewer, world, false);
    float const a = center(NormalFilter::Current);
    world.camera.position.x = .25F;
    float const b = center(NormalFilter::Current);
    ASSERT_GT(std::abs(a - b), .0001);
    world.camera.position.x = 0;
    map.transform.offset = {0, 0};
    map.transform.scale = {2, 2};
    test::publish(viewer, world, false);
    float const original = center(NormalFilter::Current);
    float const mean = center(NormalFilter::Mean);
    float const variance = center(NormalFilter::Variance);
    float const shaded = center(NormalFilter::Shaded);
    std::cout << "Environment current=" << original << " mean=" << mean << " variance=" << variance << " shaded=" << shaded
              << " resolved=" << .5 * (a + b) << '\n';
    EXPECT_NEAR(shaded, .5 * (a + b), .005 * .5 * (a + b) + 1e-6);
    EXPECT_GT(std::abs(mean - variance), .0001);
    EXPECT_NEAR(center(NormalFilter::Current), original, 1e-6);

    // The material pass owns filtering in split mode. Its consumer
    // must read the single filtered record without applying it again.
    frame.split_material_resolve = true;
    EXPECT_NEAR(center(NormalFilter::Variance), variance, 1e-6);
    auto const split = viewer.latest_completed_frame();
    ASSERT_TRUE(split && split->plan.executes(Stage::MaterialResolve));
    EXPECT_TRUE(split->stage_shader(Stage::MaterialResolve).contains("-normal-filter"));
    EXPECT_FALSE(split->stage_shader(Stage::Lighting).contains("-normal-filter"));
    EXPECT_NEAR(center(NormalFilter::Shaded), shaded, 1e-6);
    EXPECT_FALSE(viewer.frame_plan().executes(Stage::MaterialResolve));

    // Both reflection providers consume one primary guide. A change to
    // normal spread must reach them even when lighting uses four responses.
    frame.split_material_resolve = false;
    frame.capture_guides = true;
    frame.diffuse_indirect = scene::DiffuseIndirect::ScreenSpace;
    test::publish(viewer, world, true);
    for (auto method : {scene::SpecularIndirect::ScreenSpace, scene::SpecularIndirect::RayTraced}) {
        frame.specular_indirect = method;
        std::array<float, 4> representative{};
        for (auto mode : {NormalFilter::Mean, NormalFilter::Variance, NormalFilter::Shaded}) {
            ASSERT_TRUE(std::isfinite(center(mode)));
            auto const completed = viewer.latest_completed_frame();
            ASSERT_TRUE(completed);
            auto const& plan = completed->plan;
            ASSERT_TRUE(plan.executes(Stage::Reflections) && plan.executes(Stage::Composition));
            ASSERT_EQ(plan.effective.specular_indirect, method);
            ASSERT_TRUE(plan.effective.uses_screen_diffuse());
            EXPECT_TRUE(completed->stage_shader(Stage::Lighting).contains("-normal-filter"));
            auto const guide = viewer.capture_linear(Output::Normals);
            for (unsigned c = 0; c < 4; ++c) {
                auto const value = guide.pixels.at(4 * (side * side / 2) + c);
                if (mode == NormalFilter::Mean) {
                    representative[c] = value;
                } else if (c == 3 && mode == NormalFilter::Variance) {
                    EXPECT_GT(value, representative[c] + .01F);
                } else {
                    EXPECT_NEAR(value, representative[c], .001);
                }
            }
        }
    }

    // With an orthographic frontal view, tilting (1,1/255,0) should
    // reproduce the nearly identical authored XYZ direction (1,1/255,1/255).
    // Compare the environment response as well as the guide sent downstream.
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    frame.specular_indirect = scene::SpecularIndirect::Environment;
    image.pixels.clear();
    for (unsigned i = 0; i < 16; ++i) {
        image.pixels.insert(image.pixels.end(), {255, 128, 128, 255});
    }
    map.image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(image)});
    for (auto const& provider : test::primary_cases) {
        provider.apply(frame);
        auto const sample = [&](HemisphereCorrection mode) {
            frame.normal_comparison.hemisphere = mode;
            auto const value = center(NormalFilter::Current);
            EXPECT_EQ(viewer.frame_plan().effective.normal_comparison.hemisphere, mode);
            auto const guide = viewer.capture_linear(Output::Normals);
            return std::pair{value, -guide.pixels.at(4 * (side * side / 2) + 2)};
        };
        map.compression = assets::TextureCompression::None;
        test::publish(viewer, world, frame.software_primary());
        auto const authored = sample(HemisphereCorrection::Current);
        // Keep the XYZ guide as the eye crosses its horizon. This
        // environment-only metal has no diffuse or coat contribution.
        world.camera.yaw = .04F;
        auto const dark = sample(HemisphereCorrection::ViewIndependent);
        EXPECT_NEAR(dark.second, 1. / 255, .001);
        EXPECT_NEAR(dark.first, 0., 1e-6);
        EXPECT_GT(sample(HemisphereCorrection::Current).first, .001);
        world.camera.yaw = 0;
        EXPECT_NEAR(sample(HemisphereCorrection::ViewIndependent).first, authored.first, 1e-6);
        map.compression = assets::TextureCompression::BC5;
        test::publish(viewer, world, frame.software_primary());
        auto const fallback = sample(HemisphereCorrection::Current);
        auto const tilt = sample(HemisphereCorrection::Tilt);
        auto const limited = sample(HemisphereCorrection::Both);
        EXPECT_NEAR(sample(HemisphereCorrection::ViewIndependent).first, fallback.first, 1e-6);
        EXPECT_NEAR(fallback.second, 1., .001);
        EXPECT_NEAR(tilt.second, 1. / 255, .001);
        EXPECT_NEAR(limited.second, std::sqrt(1. - std::pow(254. / 255, 2)), .001);
        EXPECT_GT(std::abs(fallback.first - authored.first), .001);
        EXPECT_NEAR(tilt.first, authored.first, .005 * authored.first + 1e-6);
        EXPECT_NEAR(sample(HemisphereCorrection::Current).first, fallback.first, 1e-6);
        std::cout << std::format("Environment horizon {} XYZ={} default={} tilt={} both={}\n", provider.label, authored.first,
                                 fallback.first, tilt.first, limited.first);
    }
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
