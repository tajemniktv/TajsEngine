#include "tests/support/graphics.h"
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
    auto const normal = [](double red, bool xy) {
        // T = +X, B = -Y, N = -Z. XY is the ideal RG8 control.
        double const x = (2 * red - 255) / 255, y = 1. / 255;
        return unit({x, -y, xy ? -std::sqrt(1 - x * x - y * y) : -229. / 255});
    };
    // Each parent pixel spans one complete four-texel period. A camera
    // step of one texel moves the narrow highlight by a quarter pixel.
    // The full integral is invariant, even when the point sample changes.
    auto check_footprint = [&](unsigned low, bool xy, bool moving) {
        auto      comparison = world;
        Vec const incident = moving ? Vec{-.7, 0, -std::sqrt(.51)} : Vec{0, 0, -1};
        comparison.lights.front().properties.direction = {float(incident[0]), 0, float(incident[2])};
        auto const   shade = [&](double red) { return specular(normal(red, xy), {0, 0, -1}, incident, m.roughness); };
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
                std::cout << "Moving specular " << provider.label << " roughness=" << m.roughness << " BC5=" << xy << " mean=" << mean
                          << " NRMSE=" << std::sqrt(squared / factor) / mean << " temporal RMS=" << std::sqrt(variation / factor) / mean
                          << '\n';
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
            auto const   response = [&](Vec n) { return specular(n, {0, 0, -1}, {0, 0, -1}, roughness); };
            auto const   integral = [&](bool xy) { return (low * response(normal(80, xy)) + (4 - low) * response(normal(192, xy))) / 4; };
            double const integrated = integral(false);
            for (bool xy : {false, true}) {
                binding.compression = xy ? assets::TextureCompression::BC5 : assets::TextureCompression::None;
                for (unsigned mip : {0U, 1U, 2U}) {
                    SCOPED_TRACE(mip);
                    SCOPED_TRACE(roughness);
                    SCOPED_TRACE(xy);
                    float const scale = float(1U << mip);
                    binding.transform.scale = {scale, scale};
                    binding.transform.offset = {scale / 64, scale / 64};
                    double const red = mip == 2 ? 192 - 28 * low : mip == 1 && low == 1 ? 136 : 80;
                    auto const   expected = normal(red, xy);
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
                                std::cout << "TM1 low=" << low << " matched integral=" << integral(xy) << " roughness=" << roughness
                                          << " BC5=" << xy << " specular=" << pixel[0] << " filtered prediction=" << predicted
                                          << " integrated XYZ=" << integrated << " amplification=" << pixel[0] / integrated << '\n';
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
                            auto const traced = normal(192, xy);
                            for (unsigned c = 0; c < 3; ++c) {
                                double const value = output == Output::Normals ? traced[c] : response(traced);
                                EXPECT_NEAR(image.pixels.at(center * 4 + c), value, output == Output::Normals ? .001 : .005 * value + 1e-6);
                            }
                            if (output == Output::DirectSpecular)
                                std::cout << "TM1 base-mip specular=" << image.pixels.at(center * 4) << '\n';
                        }
                        check_footprint(low, xy, false);
                        if (low == 1)
                            check_footprint(low, xy, true);
                        test::visibility_buffer.apply(frame);
                    }
                }
            }
        }
    }
}
} // namespace
