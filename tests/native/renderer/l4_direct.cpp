#include "tests/support/graphics.h"
#include "tests/support/frame_measurement.h"
#include "engine/assets/asset_database.h"
#include "engine/graphics/diagnostics/options.h"
#include <format>
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include "engine/platform/image.h"
#include "tests/support/tm1_specular.h"

#include <array>
#include <iostream>
#include <cmath>
#include <numbers>

namespace {
using namespace tajs;
using scene::LightKind;

TEST(RendererL4DirectGpu, OffCameraShutterAndFiniteEndpoint) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned width = 101, height = 33;
    view.resize(width, height);
    auto world = test::world();
    world.camera.position = {0, 0, -8};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = width * .02F;
    world.camera.orthographic_height_m = height * .02F;
    world.camera.far_distance_m = 20;
    auto receiver = test::section(1);
    test::set_scale(receiver, {3, 2, 1});
    test::set_translation(receiver, {0, 0, .5F});
    receiver.material.base_color = {1, 1, 1};
    receiver.material.specular_factor = 0;
    receiver.bounds = test::bounds(receiver);
    auto shutter = test::section(2);
    test::set_scale(shutter, {.51F, 2, .002F});
    world.sections = {receiver, shutter};
    world.lights.front().properties.intensity = 0;
    world.lights.front().properties.shadows = false;
    for (bool local : {true, false}) {
        world.lights.resize(local ? 2 : 1);
        auto& lamp = world.lights.back();
        lamp.entity = 3;
        lamp.kind = local ? LightKind::Spot : LightKind::Directional;
        lamp.position = {3, 0, -4};
        lamp.properties.direction = local ? DirectX::XMFLOAT3{-.6F, 0, .8F} : DirectX::XMFLOAT3{.6F, 0, -.8F};
        lamp.properties.shadows = true;
        lamp.properties.color = {1, 1, 1};
        lamp.properties.intensity = std::numbers::pi_v<float> * (local ? 25.F : 1.F);
        lamp.properties.range = 12;
        lamp.properties.inner_degrees = 24;
        lamp.properties.outer_degrees = 30;
        // Front face z=0. At z=-2 the central light connection crosses
        // x=1.5. At z=-6 only the directional ray reaches x=4.5.
        for (auto position : {DirectX::XMFLOAT3{3, 0, -2}, DirectX::XMFLOAT3{1.5F, 0, -2}, DirectX::XMFLOAT3{4.5F, 0, -6}}) {
            test::set_translation(world.sections[1], position);
            world.sections[1].bounds = test::bounds(world.sections[1]);
            world.bounds = {{-1.5F, -1, -6.01F}, {5, 1, 1}};
            test::publish(view, world, true);
            for (auto method : {Technique::Off, Technique::Hard, Technique::RayTraced}) {
                FrameOptions frame{.technique = method,
                                   .ambient_occlusion = false,
                                   .specular_indirect = scene::SpecularIndirect::Off,
                                   .diffuse_indirect = scene::DiffuseIndirect::Off};
                frame.environment_lighting = frame.visible_background = frame.surface_emission = frame.transmission =
                    frame.direct_specular = false;
                SCOPED_TRACE(std::format("local={} z={} x={} method={}", local, position.z, position.x, static_cast<int>(method)));
                view.draw(world.camera, frame);
                auto const& plan = view.frame_plan();
                ASSERT_TRUE(plan.available());
                ASSERT_EQ(plan.effective.technique, method);
                if (method == Technique::Off) {
                    for (auto stage : {Stage::Shadow, Stage::Visibility, Stage::LocalShadows, Stage::LocalShadowMask})
                        EXPECT_FALSE(plan.pass(stage).required);
                    EXPECT_FALSE(plan.trace_local_shadows);
                }
                auto const image = view.capture_linear();
                auto const ids = view.capture_surface_ids();
                ASSERT_EQ(std::ranges::count(ids.pixels, 2U), 0);
                unsigned edges = 0, disagreements = 0;
                for (unsigned x = 0; x < width; ++x) {
                    auto const   index = width * (height / 2) + x;
                    double const u = .02 * (double(x) - width / 2);
                    double const depth = -position.z;
                    double const dx = local ? 3. - u : 3.;
                    double const at_shutter = u + dx * depth / 4.;
                    double const gap = std::abs(at_shutter - position.x) - .255;
                    bool const   blocked = method != Technique::Off && (!local || depth < 4) && gap < 0;
                    double const r = std::hypot(dx, 4.);
                    double const expected = blocked ? 0. : 4. / r * (local ? 25. / (r * r) : 1.);
                    double const actual = image.pixels.at(4 * index);
                    if (method == Technique::Hard && std::abs(gap) < .04 && (!local || depth < 4)) {
                        ++edges;
                        disagreements += (actual == 0) != blocked;
                        continue;
                    }
                    ASSERT_NEAR(actual, expected, expected == 0 ? 0 : .002 * expected + 1e-6) << x;
                }
                if (method == Technique::Hard)
                    std::cout << std::format("Map local={} z={} x={} boundary={} differences={}\n", local, position.z, position.x, edges,
                                             disagreements);
                if (method != Technique::Off) {
                    frame.shadow_receiver = ShadowReceiverRequest{width / 2, height / 2, local ? 1U : 0U};
                    view.draw(world.camera, frame);
                    auto const evidence = view.shadow_receiver(*frame.shadow_receiver);
                    ASSERT_TRUE(evidence && evidence->receiver);
                    EXPECT_EQ(evidence->source, method == Technique::Hard ? ReceiverSource::Map : ReceiverSource::Ray);
                    EXPECT_EQ(evidence->sample.visibility, position.x == 1.5F || (!local && position.z == -6) ? 0.F : 1.F);
                }
            }
        }
    }
}

TEST(RendererL4DirectGpu, AnalyticReceiverRadiance) {
    using namespace renderer;
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned side = 17;
    viewer.resize(side, side);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto&                           box = world.sections.emplace_back(test::section(1));
    constexpr std::array<double, 3> albedo{.125, .5, .875};
    box.material.base_color = {.125F, .5F, .875F};
    box.material.metallic = 0;
    box.material.roughness = .5F;
    box.material.index_of_refraction = 1.5F;
    box.material.specular_factor = 1;
    auto& light = world.lights.front();
    light.entity = 2;
    light.properties.shadows = false;
    light.properties.range = 10;
    light.properties.intensity = 8;
    light.properties.color = {1, .5F, .25F};
    light.properties.inner_degrees = 30;
    light.properties.outer_degrees = 60;
    constexpr std::array<double, 3> tint{1, .5, .25};
    constexpr double                luminance = .2126 + .7152 / 2 + .0722 / 4;

    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;

    // The center ray hits (0,0,-.5) at normal view. Local sources deliver
    // 8 cd / distance² before receiver projection. Spot aims along +Z.
    // The 3-4-5 offset is in the cubic penumbra between the two cone cosines.
    double const t = (.8 - .5) / (std::sqrt(3.) / 2 - .5);
    struct Case {
        LightKind         kind;
        DirectX::XMFLOAT3 position, direction;
        double            cosine, incident;
    };
    Case const cases[]{
        {LightKind::Directional, {}, {0, 0, -1}, 1, 8},
        {LightKind::Directional, {}, {.6F, 0, -.8F}, .8, 8},
        {LightKind::Point, {0, 0, -2.5F}, {}, 1, 2},
        {LightKind::Point, {3, 0, -4.5F}, {}, .8, 8. / 25},
        {LightKind::Spot, {0, 0, -2.5F}, {0, 0, 1}, 1, 2},
        {LightKind::Spot, {3, 0, -4.5F}, {0, 0, 1}, .8, 8. / 25 * t * t * (3 - 2 * t)},
        {LightKind::Spot, {3, 0, -1.5F}, {0, 0, 1}, 1 / std::sqrt(10.), 0},
    };
    for (auto const& provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        provider.apply(frame);
        for (auto const& sample : cases) {
            SCOPED_TRACE(static_cast<int>(sample.kind));
            SCOPED_TRACE(sample.cosine);
            light.kind = sample.kind;
            light.position = sample.position;
            light.properties.direction = sample.direction;
            test::publish(viewer, world, frame.software_primary());

            // At V=N the Smith term reduces to G1(L) and N.H=V.H.
            // Integrate the delta light analytically, using alpha=1/4.
            using std::numbers::pi;
            double const mu = sample.cosine;
            auto         fresnel = [](double c) { return .04 + .96 * std::pow(1 - c, 5); };
            double const h2 = (1 + mu) / 2;
            double const d = 16 / (pi * std::pow(16 - 15 * h2, 2));
            double const g = 2 * mu / (mu + std::sqrt((1 + 15 * mu * mu) / 16));
            double const reflected = fresnel(std::sqrt(h2)) * d * g / 4;
            double const transmitted = .96 * (1 - fresnel(mu)) * mu / pi;
            for (auto output : {Output::DirectDiffuse, Output::DirectSpecular, Output::Lighting}) {
                SCOPED_TRACE(static_cast<int>(output));
                select_frame_output(frame, output);
                viewer.draw(world.camera, frame);
                ASSERT_TRUE(viewer.frame_plan().available());
                ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                auto const image = viewer.capture_linear(output);
                ASSERT_EQ(image.pixels.size(), side * side * 4);
                for (unsigned c = 0; c < 3; ++c) {
                    SCOPED_TRACE(c);
                    double const response = (output == Output::DirectDiffuse ? 0 : reflected) +
                                            (output == Output::DirectSpecular ? 0 : transmitted * albedo[c]);
                    double const expected = sample.incident * tint[c] / luminance * response;
                    EXPECT_NEAR(image.pixels.at((side * side / 2) * 4 + c), expected, expected == 0 ? 0 : .002 * expected + 1e-6);
                }
            }
        }
    }
}

TEST(RendererL4DirectGpu, NormalFootprintSpecular) {
    using namespace renderer;
    using namespace test::tm1;
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned side = 33, center = side * side / 2;
    viewer.resize(side, side);
    Renderer           resolved(device, test::shader_assets());
    constexpr unsigned factor = 4;
    resolved.resize(side * factor, side * factor);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = float(side) / 32;
    auto& box = world.sections.emplace_back(test::section(1));
    auto& m = box.material;
    m.metallic = 0;
    m.specular_factor = 1;
    m.index_of_refraction = 1.5F;
    auto& light = world.lights.front();
    light.entity = 2;
    light.properties.shadows = false;
    light.properties.intensity = 1;
    light.properties.color = {1, 1, 1};
    light.properties.direction = {0, 0, -1};
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    // The front plane spans 32 pixels. Two endpoint codes fit one
    // BC4 channel. A second duty cycle distinguishes all three mips.
    auto& binding = m.normal_texture;
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    using enum assets::TextureCompression;
    auto const normal = [](double red, assets::TextureCompression codec) {
        // T = +X, B = -Y, N = -Z. XY is the ideal RG8 control.
        // These stripes and their box reductions have even RGB and opaque
        // alpha. The two mode 6 endpoints therefore round RGB up one.
        double const bias = codec == BC7 ? 2 : 0;
        double const x = (2 * red - 255 + bias) / 255, y = (1 + bias) / 255;
        return unit({x, -y, codec == BC5 ? -std::sqrt(1 - x * x - y * y) : -(229. + bias) / 255});
    };
    // Each parent pixel spans one complete four-texel period. A camera
    // step of one texel moves the narrow highlight by a quarter pixel.
    // The full integral is invariant, even when the point sample changes.
    auto check_footprint = [&](unsigned low, bool moving) {
        auto      comparison = world;
        Vec const incident = moving ? Vec{-.7, 0, -std::sqrt(.51)} : Vec{0, 0, -1};
        comparison.lights.front().properties.direction = {float(incident[0]), 0, float(incident[2])};
        auto const   shade = [&](double red) { return specular(normal(red, binding.compression), {0, 0, -1}, incident, m.roughness); };
        double const mean = (low * shade(80) + (factor - low) * shade(192)) / factor;
        SCOPED_TRACE(moving);
        if (moving)
            ASSERT_GT(shade(80), 10 * shade(192));
        for (auto const& provider : test::primary_cases) {
            SCOPED_TRACE(provider.label);
            auto settings = frame;
            provider.apply(settings);
            select_frame_output(settings, Output::DirectSpecular);
            test::publish(resolved, comparison, settings.software_primary());
            if (moving)
                test::publish(viewer, comparison, settings.software_primary());
            double squared = 0, variation = 0, previous = 0;
            for (unsigned step = 0; step < (moving ? factor + 1 : 1U); ++step) {
                SCOPED_TRACE(step);
                // Bias both grids off nearest boundaries without changing
                // the one-period integral or the four fine texel identities.
                comparison.camera.position.x = moving ? (float(step) + .25F) / (32 * factor) : 0.F;
                resolved.draw(comparison.camera, settings);
                ASSERT_TRUE(resolved.frame_plan().available());
                ASSERT_TRUE(provider.matches(resolved.frame_plan()));
                auto const fine = resolved.capture_linear(Output::DirectSpecular);
                ASSERT_EQ(fine.pixels.size(), side * side * factor * factor * 4);
                double             average = 0;
                constexpr unsigned start = side / 2 * factor;
                for (unsigned y = 0; y < factor; ++y)
                    for (unsigned x = 0; x < factor; ++x) {
                        double const value = fine.pixels.at(((start + y) * side * factor + start + x) * 4);
                        double const expected = shade((x + step) % factor < low ? 80 : 192);
                        EXPECT_NEAR(value, expected, .005 * expected + 1e-6);
                        average += value / (factor * factor);
                    }
                EXPECT_NEAR(average, mean, .005 * mean + 1e-6);
                if (!moving)
                    continue;
                viewer.draw(comparison.camera, settings);
                ASSERT_TRUE(viewer.frame_plan().available());
                ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                auto const   image = viewer.capture_linear(Output::DirectSpecular);
                double const value = image.pixels.at(center * 4);
                // Validate the declared sampling rule separately from its
                // error against the area integral. Raster selects mip two.
                double const red = settings.software_primary() ? ((factor / 2 + step) % factor < low ? 80 : 192) : 192 - 28 * low;
                double const expected = shade(red);
                EXPECT_NEAR(value, expected, .005 * expected + 1e-6);
                if (step < factor)
                    squared += (value - mean) * (value - mean);
                if (step)
                    variation += (value - previous) * (value - previous);
                previous = value;
            }
            if (moving)
                std::cout << "Moving specular " << provider.label << " roughness=" << m.roughness
                          << " codec=" << assets::texture_compression_label(binding.compression) << " mean=" << mean
                          << " NRMSE=" << std::sqrt(squared / factor) / mean << " temporal RMS=" << std::sqrt(variation / factor) / mean
                          << '\n';
        }
    };
    // Each resolved pixel covers one whole texel. At scale four, a
    // jittered primary covers exactly one stripe period at every phase.
    // Black diffuse isolates the dielectric lobe even in Path Reference.
    auto check_readers = [&]() {
        auto  comparison = world;
        auto& surface = comparison.sections.front().material;
        surface.base_color = {0, 0, 0};
        Vec const incident{-.7, 0, -std::sqrt(.51)};
        comparison.lights.front().properties.direction = {-.7F, 0, float(incident[2])};
        auto const shade = [&](double red) { return specular(normal(red, binding.compression), {0, 0, -1}, incident, surface.roughness); };
        auto const low = shade(80), high = shade(192);
        ASSERT_GT(low, 10 * high);
        for (unsigned scale : {1U, 4U}) {
            surface.normal_texture.transform.scale = {float(scale), float(scale)};
            surface.normal_texture.transform.offset = {.5F / 32, .5F / 32};
            for (auto const& provider : test::primary_cases) {
                auto settings = frame;
                provider.apply(settings);
                select_frame_output(settings, Output::DirectSpecular);
                test::publish(viewer, comparison, settings.software_primary());
                viewer.draw(comparison.camera, settings);
                ASSERT_TRUE(provider.matches(viewer.frame_plan()));
                double const expected = scale == 1 || settings.software_primary() ? low : shade(164);
                auto const   value = viewer.capture_linear(Output::DirectSpecular).pixels.at(center * 4);
                std::cout << "Footprint " << provider.label << " scale=" << scale
                          << " codec=" << assets::texture_compression_label(binding.compression) << " rough=" << m.roughness
                          << " value=" << value << " expected=" << expected << '\n';
                ASSERT_NEAR(value, expected, .005 * expected + 1e-6);
            }
            FrameOptions path;
            path.output = Output::PathReference;
            path.reference_samples = 32;
            path.reference_samples_per_frame = 32;
            path.reference_bounces = 1;
            test::publish(viewer, comparison, true);
            viewer.draw(comparison.camera, path);
            auto const completed = viewer.latest_completed_frame();
            ASSERT_TRUE(completed && completed->plan.available() && completed->plan.integrates_paths());
            ASSERT_EQ(completed->path_samples_total, 32U);
            auto const image = viewer.capture_linear(Output::PathReference);
            double     sum = 0;
            for (unsigned y = 8; y < 24; ++y) {
                for (unsigned x = 8; x < 24; ++x) {
                    auto const value = image.pixels.at((y * side + x) * 4);
                    if (scale == 1) {
                        double const expected = x % 4 == 0 ? low : high;
                        ASSERT_NEAR(value, expected, .005 * expected + 1e-6) << x << "," << y;
                    }
                    sum += value;
                }
            }
            double const fraction = (sum / 256 - high) / (low - high);
            std::cout << "Footprint TajsPT scale=" << scale << " codec=" << assets::texture_compression_label(binding.compression)
                      << " rough=" << m.roughness << " low_fraction=" << fraction << " mean=" << sum / 256
                      << " integral=" << .25 * low + .75 * high << " shader=" << completed->stage_shader(Stage::Reference) << '\n';
            EXPECT_NEAR(fraction, .25, 6 * std::sqrt(.25 * .75 / (256 * 32)) + .005);
        }
    };
    Renderer::SourceHit first;
    for (unsigned low : {2U, 1U}) {
        SCOPED_TRACE(low);
        std::vector<std::uint8_t> bytes;
        for (unsigned i = 0; i < 32 * 32; ++i)
            bytes.insert(bytes.end(), {static_cast<std::uint8_t>((i % 4) < low ? 80 : 192), 128, 242, 255});
        binding.image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png({32, 32, bytes})});
        for (float roughness : {.25F, .5F}) {
            m.roughness = roughness;
            auto const response = [&](Vec n) { return specular(n, {0, 0, -1}, {0, 0, -1}, roughness); };
            auto const integral = [&](assets::TextureCompression codec) {
                return (low * response(normal(80, codec)) + (4 - low) * response(normal(192, codec))) / 4;
            };
            double const integrated = integral(None);
            for (auto codec : {None, BC5, BC7}) {
                binding.compression = codec;
                SCOPED_TRACE(int(codec));
                if (low == 1) {
                    ASSERT_NO_FATAL_FAILURE(check_readers());
                }
                for (unsigned mip : {0U, 1U, 2U}) {
                    SCOPED_TRACE(mip);
                    SCOPED_TRACE(roughness);
                    float const scale = float(1U << mip);
                    binding.transform.scale = {scale, scale};
                    binding.transform.offset = {scale / 64, scale / 64};
                    double const red = mip == 2 ? 192 - 28 * low : mip == 1 && low == 1 ? 136 : 80;
                    auto const   expected = normal(red, binding.compression);
                    test::publish(viewer, world, false);
                    for (auto output : {Output::Normals, Output::DirectSpecular}) {
                        select_frame_output(frame, output);
                        viewer.draw(world.camera, frame);
                        ASSERT_TRUE(viewer.frame_plan().available());
                        ASSERT_TRUE(test::visibility_buffer.matches(viewer.frame_plan()));
                        auto const hits = viewer.capture_source_hits();
                        ASSERT_EQ(hits.size(), side * side);
                        ASSERT_EQ(hits[center].entity, 1U);
                        ASSERT_NE(hits[center].triangle, ~0U);
                        if (!first.entity)
                            first = hits[center];
                        ASSERT_EQ(first, hits[center]);
                        auto const image = viewer.capture_linear(output);
                        ASSERT_EQ(image.pixels.size(), side * side * 4);
                        auto const* pixel = image.pixels.data() + center * 4;
                        if (output == Output::Normals) {
                            for (unsigned c = 0; c < 3; ++c)
                                EXPECT_NEAR(pixel[c], expected[c], .001);
                        } else {
                            double const predicted = response(expected);
                            for (unsigned c = 0; c < 3; ++c)
                                EXPECT_NEAR(pixel[c], predicted, .005 * predicted + 1e-6);
                            if (mip == 2) {
                                std::cout << "TM1 low=" << low << " matched integral=" << integral(codec) << " roughness=" << roughness
                                          << " codec=" << assets::texture_compression_label(binding.compression) << " specular=" << pixel[0]
                                          << " filtered prediction=" << predicted << " integrated XYZ=" << integrated
                                          << " amplification=" << pixel[0] / integrated << '\n';
                                EXPECT_GT(pixel[0], integrated);
                            }
                        }
                    }
                    if (mip == 2) {
                        // Same receiver and UV. Traced hits currently use the
                        // resident base mip, so this point lands on code 192.
                        test::software_primary.apply(frame);
                        test::publish(viewer, world, true);
                        for (auto output : {Output::Normals, Output::DirectSpecular}) {
                            select_frame_output(frame, output);
                            viewer.draw(world.camera, frame);
                            ASSERT_TRUE(viewer.frame_plan().available());
                            ASSERT_TRUE(test::software_primary.matches(viewer.frame_plan()));
                            auto const image = viewer.capture_linear(output);
                            auto const traced = normal(192, codec);
                            for (unsigned c = 0; c < 3; ++c) {
                                double const value = output == Output::Normals ? traced[c] : response(traced);
                                EXPECT_NEAR(image.pixels.at(center * 4 + c), value, output == Output::Normals ? .001 : .005 * value + 1e-6);
                            }
                            if (output == Output::DirectSpecular)
                                std::cout << "TM1 base-mip codec=" << assets::texture_compression_label(binding.compression)
                                          << " specular=" << image.pixels.at(center * 4) << '\n';
                        }
                        check_footprint(low, false);
                        if (low == 1)
                            check_footprint(low, true);
                        test::visibility_buffer.apply(frame);
                    }
                }
            }
        }
    }
}

TEST(RendererL4DirectGpu, NormalFilterComparison) {
    using namespace renderer;
    using namespace test::tm1;
    graphics::Device   device(test::validation());
    Renderer           view(device, test::shader_assets());
    constexpr unsigned side = 64, center = 4 * (side / 2 * side + side / 2);
    view.resize(side, side);
    auto world = test::world();
    world.camera.position = {-.5F / side, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 1;
    auto& m = world.sections.emplace_back(test::section(1)).material;
    m.base_color = {0, 0, 0};
    m.metallic = 0;
    m.roughness = .25F;
    m.specular_factor = 1;
    m.index_of_refraction = 1.5F;
    auto& light = world.lights.front();
    light.entity = 2;
    light.properties.shadows = false;
    light.properties.intensity = 1;
    light.properties.color = {1, 1, 1};
    light.properties.direction = {-.7F, 0, -std::sqrt(.51F)};
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .capture_guides = true};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    auto const             shade = [](Vec n, double r) { return specular(n, {0, 0, -1}, {-.7, 0, -std::sqrt(.51)}, r); };
    constexpr std::array   modes{NormalFilter::Current, NormalFilter::Mean, NormalFilter::Variance, NormalFilter::Shaded};
    assets::TextureBinding binding;
    binding.sampling = {assets::TextureFilter::Nearest, assets::TextureFilter::Nearest, assets::TextureMipFilter::Nearest};
    // A pixel covers two columns with unequal vector lengths. This
    // separates normalization order from broadening and shaded area.
    for (bool constant : {true, false}) {
        core::RgbaImage image{side, side, {}};
        for (unsigned i = 0; i < side * side; ++i) {
            if (constant || i % 2 == 0) {
                image.pixels.insert(image.pixels.end(), {80, 128, 242, 255});
            } else {
                image.pixels.insert(image.pixels.end(), {192, 128, 190, 255});
            }
        }
        binding.image = std::make_shared<assets::ImageAsset const>(assets::ImageAsset{platform::encode_texture_png(image)});
        auto const   a = unit({-95, -1, -229}), b = constant ? a : unit({129, -1, -125});
        auto const   raw = constant ? a : unit({17, -1, -177});
        Vec const    sum{a[0] + b[0], a[1] + b[1], a[2] + b[2]};
        double const length = .5 * std::hypot(sum[0], sum[1], sum[2]);
        auto const   mean = unit(sum);
        auto const   integral = .5 * (shade(a, .25) + shade(b, .25));
        for (unsigned scale : {2U, 4U}) {
            binding.transform.scale = {float(scale), float(scale)};
            for (bool paint : {false, true}) {
                m.normal_texture = paint ? assets::TextureBinding{} : binding;
                m.masked_layer.reset();
                if (paint) {
                    auto& layer = m.masked_layer.emplace();
                    layer.mask.image = test::texel({255, 0, 0, 255});
                    layer.color = {0, 0, 0};
                    layer.roughness = m.roughness;
                    layer.normal_map = binding;
                }
                test::publish(view, world, false);
                auto const uploaded = view.material_mips().uploaded_bytes;
                for (auto output : {Output::DirectSpecular, Output::Lighting}) {
                    select_frame_output(frame, output);
                    for (auto mode :
                         {NormalFilter::Current, NormalFilter::Mean, NormalFilter::Variance, NormalFilter::Shaded, NormalFilter::Current}) {
                        frame.normal_comparison.filter = mode;
                        view.draw(world.camera, frame);
                        auto const& plan = view.frame_plan();
                        ASSERT_TRUE(plan.available() && test::visibility_buffer.matches(plan));
                        ASSERT_EQ(plan.effective.normal_comparison.filter, mode);
                        auto const completed = view.latest_completed_frame();
                        ASSERT_TRUE(completed);
                        for (auto stage : {Stage::Surface, Stage::Lighting}) {
                            auto const kernel = completed->stage_shader(stage);
                            ASSERT_FALSE(kernel.empty());
                            EXPECT_EQ(kernel.contains("-normal-filter"), mode != NormalFilter::Current) << kernel;
                        }
                        if (mode != NormalFilter::Current)
                            EXPECT_TRUE(plan.lighting_history_invalidated);
                        EXPECT_EQ(view.material_mips().uploaded_bytes, uploaded);
                        auto const guide = view.capture_linear(Output::Normals);
                        auto const value = view.capture_linear(output).pixels.at(center);
                        // At 4x each quadrant is already reduced to the
                        // same mip-one mean. Four taps cannot recover it.
                        bool const   resolved = scale == 2 && mode != NormalFilter::Current;
                        auto const   n = resolved ? mean : raw;
                        double const rough =
                            resolved && mode == NormalFilter::Variance ? std::pow(std::pow(.25, 4) + (1 - length) / length, .25) : .25;
                        double const expected = resolved && mode == NormalFilter::Shaded ? integral : shade(n, rough);
                        std::cout << std::format(
                            "Filter {} scale={} constant={} paint={} output={} value={} expected={} area={} rough={}\n",
                            normal_filter_names.at(static_cast<unsigned>(mode)), scale, constant, paint, static_cast<int>(output), value,
                            expected, integral, guide.pixels.at(center + 3));
                        for (unsigned c = 0; c < 3; ++c) {
                            ASSERT_NEAR(guide.pixels.at(center + c), n[c], .001);
                        }
                        ASSERT_NEAR(guide.pixels.at(center + 3), rough, .001);
                        ASSERT_NEAR(value, expected, .005 * expected + 1e-6);
                        if (!constant && (!resolved || mode != NormalFilter::Shaded))
                            EXPECT_GT(std::abs(value - integral), .005 * integral + 1e-6);
                    }
                }
            }
        }
    }
    // Same visible work, rotated order and no readback in the timestamps.
    if (device.timestamp_frequency() && graphics::graphics_diagnostics_options().gpu_timestamps &&
        !device.diagnostics_status().gpu_validation) {
        view.resize(512, 512);
        m.masked_layer.reset();
        binding.transform.scale = {16, 16};
        m.normal_texture = binding;
        test::publish(view, world, false);
        std::array<std::vector<double>, 4> timings;
        for (unsigned round = 0; round < 16; ++round) {
            for (unsigned offset = 0; offset < modes.size(); ++offset) {
                auto const index = (round + offset) % modes.size();
                frame.normal_comparison.filter = modes[index];
                view.draw(world.camera, frame);
                auto const completed = view.latest_completed_frame();
                ASSERT_TRUE(completed && completed->plan.available());
                ASSERT_EQ(completed->plan.effective.normal_comparison.filter, modes[index]);
                if (round >= 4) {
                    timings[index].push_back(test::frame_cost(*completed).pass_ms[static_cast<unsigned>(Stage::Lighting)]);
                }
            }
        }
        for (unsigned i = 0; i < modes.size(); ++i) {
            std::cout << std::format("Filter timing {} p05/50/95 ms {} {} {}\n", normal_filter_names[i], test::percentile(timings[i], .05),
                                     test::percentile(timings[i], .5), test::percentile(timings[i], .95));
        }
    }
}
} // namespace
