#include "tests/support/primary_cases.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <cmath>
#include <format>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using Rgb = std::array<double, 3U>;
constexpr unsigned extent = 9U;
constexpr double   pi = std::numbers::pi;

using tajs::test::require;

Rgb center(platform::LinearImage const& image) {
    auto const offset = (static_cast<std::size_t>(image.height / 2U) * image.width + image.width / 2U) * 4U;
    return {image.pixels.at(offset), image.pixels.at(offset + 1U), image.pixels.at(offset + 2U)};
}

Rgb mean(platform::LinearImage const& image) {
    Rgb result{};
    for (std::size_t offset = 0U; offset < image.pixels.size(); offset += 4U) {
        for (unsigned c = 0U; c < 3U; ++c) {
            require(std::isfinite(image.pixels[offset + c]) && image.pixels[offset + c] >= 0,
                    "Scattering transport must produce finite nonnegative radiance.");
            result[c] += image.pixels[offset + c];
        }
    }
    for (auto& channel : result)
        channel /= image.width * image.height;
    return result;
}

void expect(Rgb actual, Rgb wanted, double tolerance, char const* message) {
    for (unsigned c = 0U; c < 3U; ++c) {
        if (!std::isfinite(actual[c]) || std::abs(actual[c] - wanted[c]) > tolerance * std::max(1.0, std::abs(wanted[c]))) {
            throw std::runtime_error(std::format("{} channel {}: got {}, expected {}.", message, c, actual[c], wanted[c]));
        }
    }
}

std::shared_ptr<assets::MeshAsset const> sheet() {
    auto result = std::make_shared<assets::MeshAsset>();
    result->vertices = {{.position = {-2, -2, 0}, .normal = {0, 0, -1}, .uv = {0, 0}, .tangent = {1, 0, 0, 1}},
                        {.position = {2, -2, 0}, .normal = {0, 0, -1}, .uv = {1, 0}, .tangent = {1, 0, 0, 1}},
                        {.position = {2, 2, 0}, .normal = {0, 0, -1}, .uv = {1, 1}, .tangent = {1, 0, 0, 1}},
                        {.position = {-2, 2, 0}, .normal = {0, 0, -1}, .uv = {0, 1}, .tangent = {1, 0, 0, 1}}};
    result->indices = {0, 2, 1, 0, 3, 2};
    result->min = {-2, -2, 0};
    result->max = {2, 2, 0};
    result->texcoord_mask = 1U;
    return result;
}

scene::RenderWorldSnapshot base_world() {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = .2F;
    world.lights.front().properties.shadows = false;
    world.lights.front().properties.intensity = 0;
    world.lights.front().properties.color = {1, 1, 1};
    return world;
}

std::array<renderer::FrameOptions, tajs::test::primary_cases.size() + 1> modes() {
    std::array<renderer::FrameOptions, tajs::test::primary_cases.size() + 1> modes{};
    for (auto& mode : modes) {
        mode.ambient_occlusion = false;
        mode.reference_samples = 1U;
        mode.reference_bounces = 1U;
    }
    for (std::size_t i = 0; i < tajs::test::primary_cases.size(); ++i)
        tajs::test::primary_cases[i].apply(modes[i]);
    modes.back().output = renderer::Output::PathReference;
    return modes;
}

Rgb direct(renderer::Renderer& viewer, scene::RenderWorldSnapshot& world, renderer::FrameOptions options) {
    auto const capture = [&](float lux) {
        world.lights.front().properties.intensity = lux;
        static_cast<void>(test::publish(viewer, world, true));
        viewer.draw(world.camera, options);
        return center(
            viewer.capture_linear(options.output == renderer::Output::PathReference ? options.output : renderer::Output::Lighting));
    };
    auto const off = capture(0);
    auto       on = capture(10);
    for (unsigned c = 0; c < 3; ++c)
        on[c] -= off[c];
    return on;
}

void verify_surface_models(renderer::Renderer& viewer) {
    auto world = base_world();
    world.sections = {test::section(7U)};
    world.sections[0].mesh = sheet();
    auto& material = world.sections[0].material;
    material.index_of_refraction = 1;
    material.transmission = 1;
    material.scatter = .6F;
    material.multiscatter_color = {.3F, .6F, .9F};
    for (float g : {-.8F, 0.F, .8F}) {
        material.scatter_anisotropy = g;
        for (bool back : {false, true}) {
            world.lights.front().properties.direction = {0, 0, back ? 1.F : -1.F};
            double const fraction = (1 + (back ? g : -g)) * .5;
            double const response = 10 * .6 * fraction / pi;
            for (auto mode : modes()) {
                expect(direct(viewer, world, mode), {.3 * response, .6 * response, .9 * response}, .003,
                       "Thin scatter hemisphere split across camera providers");
            }
        }
    }
    material = {};
    material.base_color = {1, 1, 1};
    material.metallic = 1;
    material.roughness = .35F;
    constexpr double angle = pi / 6;
    double const     nv = std::cos(angle), tangent = std::sin(angle), alpha = .35 * .35;
    world.camera.position = {static_cast<float>(6 * tangent), 0, static_cast<float>(-6 * nv)};
    world.camera.yaw = static_cast<float>(-angle);
    world.lights.front().properties.direction = {static_cast<float>(tangent), 0, static_cast<float>(-nv)};
    double const visibility = 1 / (4 * nv * std::sqrt(alpha * alpha * tangent * tangent + nv * nv));
    double const ordinary_denom = alpha * alpha * nv * nv + tangent * tangent;
    double const ordinary = 10 * nv * visibility * alpha * alpha / (pi * ordinary_denom * ordinary_denom);
    double const retro = 10 * nv * visibility / (pi * alpha * alpha);
    for (float factor : {0.F, .35F, 1.F}) {
        material.retroreflection = factor;
        double const response = ordinary + factor * (retro - ordinary);
        for (auto mode : modes()) {
            expect(direct(viewer, world, mode), {response, response, response}, .006,
                   "MRM retroreflection must move the base GGX peak toward the view/light alignment");
        }
    }
}

std::shared_ptr<std::vector<std::uint8_t> const> uniform_environment() {
    constexpr std::string_view             header = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
    auto                                   bytes = std::make_shared<std::vector<std::uint8_t>>(header.begin(), header.end());
    constexpr std::array<std::uint8_t, 8U> pixels{128, 128, 128, 129, 128, 128, 128, 129};
    bytes->insert(bytes->end(), pixels.begin(), pixels.end());
    return bytes;
}

platform::LinearImage reference(renderer::Renderer& viewer, scene::RenderWorldSnapshot const& world, unsigned samples) {
    static_cast<void>(test::publish(viewer, world, true));
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_samples = samples;
    frame.reference_samples_per_frame = 16U;
    frame.reference_bounces = 16U;
    while (viewer.path_samples() < samples)
        viewer.draw(world.camera, frame);
    return viewer.capture_linear(frame.output);
}

void verify_volume(renderer::Renderer& viewer) {
    auto world = base_world();
    world.environment.encoded = uniform_environment();
    auto const empty = mean(reference(viewer, world, 1U));
    world.sections = {test::section(7U)};
    auto& object = world.sections[0];
    test::set_scale(object, {2, 2, 2});
    auto& material = object.material;
    material.base_color = {1, 1, 1};
    material.index_of_refraction = 1;
    material.transmission = 1;
    material.thickness_m = 1;
    // A black slab map must leave the closed boundary and actual path length intact.
    material.thickness_texture.image = test::texel({255, 0, 255, 255});
    // At 2 m the beam carries the twelfth root of the authored 24 m transmission.
    // A logarithm floor of 1e-30 would more than triple the green channel.
    material.attenuation_color = {0, 1.e-36F, 1.e-24F};
    material.attenuation_distance_m = 24;
    expect(mean(reference(viewer, world, 1U)), {0, empty[1] * .001, empty[2] * .01}, .00001,
           "Short Beer path through black and strongly absorbing channels");
    material.attenuation_color = {std::exp(-1.F), std::exp(-1.F), std::exp(-1.F)};
    material.attenuation_distance_m = 1;
    auto const absorbed_image = reference(viewer, world, 1U);
    auto const absorbed = mean(absorbed_image);
    auto       wanted = empty;
    for (auto& c : wanted)
        c *= std::exp(-2.0);
    expect(absorbed, wanted, .0001, "Measured two-meter Beer path");
    material.scatter = 1;
    material.multiscatter_color = {};
    require(reference(viewer, world, 1U).pixels == absorbed_image.pixels,
            "Exactly black scattering albedo must retain the deterministic absorption result bit for bit.");
    material.multiscatter_color = {1, 1, 1};
    material.attenuation_distance_m = 0;
    expect(mean(reference(viewer, world, 1U)), empty, .0001, "Infinite mean free path must not invent volumetric density");
    material.attenuation_distance_m = 1;
    for (float g : {-.65F, 0.F, .75F}) {
        material.scatter_anisotropy = g;
        expect(mean(reference(viewer, world, 512U)), empty, .065,
               "Conservative scattering must preserve a uniform incident radiance field within finite-depth Monte Carlo error");
    }
    material.scatter_anisotropy = 0;
    material.multiscatter_color = {.2F, .5F, .8F};
    auto const colored = mean(reference(viewer, world, 512U));
    require(colored[0] > absorbed[0] + .02 && colored[1] > colored[0] + .04 && colored[2] > colored[1] + .04 && colored[2] < empty[2],
            "Actual internal scattering must add colored in-scattering above the unscattered Beer beam.");
    material.multiscatter_color = {1, 1, 1};
    material.index_of_refraction = 1.38F;
    material.roughness = .15F;
    material.attenuation_distance_m = 4;
    expect(mean(reference(viewer, world, 512U)), empty, .12,
           "Refraction, internal collisions and exits must keep the same medium identity and finite radiance");
    material.index_of_refraction = 1;
    material.scatter = 0;
    material.attenuation_distance_m = 2;
    auto inner = test::section(8U);
    inner.material = material;
    inner.material.attenuation_distance_m = 1;
    world.sections.push_back(inner);
    // The orthographic ray travels .5 m in the outer medium, 1 m inside the
    // inner cube, then .5 m in the restored outer medium: optical depth 1.5.
    // Four boundaries reach Russian roulette, unlike the exact two-boundary
    // Beer fixture above. A one-sample image is therefore not deterministic.
    // With these pure-absorption, index-matched media, surviving paths have
    // unit weight and probability exp(-1.5), giving a Bernoulli variance.
    constexpr unsigned nested_samples = 2048U;
    auto const         nested_transmittance = std::exp(-1.5);
    auto const         trials = static_cast<double>(extent) * extent * nested_samples;
    auto const         standard_error = std::sqrt(nested_transmittance * (1 - nested_transmittance) / trials);
    auto const         confidence_margin = 5 * std::max({empty[0], empty[1], empty[2]}) * standard_error;
    wanted = empty;
    for (auto& c : wanted)
        c *= nested_transmittance;
    expect(mean(reference(viewer, world, nested_samples)), wanted, .0001 + confidence_margin,
           "Nested boundary exit must restore the outer medium within the analytic roulette confidence bound");
    std::cout << "Thin scattering, retroreflection, conservative volume energy, colored scattering and nested media passed.\n";
}
} // namespace

TEST(RendererScatteringTransportGpu, Contracts) {
    graphics::Device   device(tajs::test::validation());
    renderer::Renderer viewer(device, tajs::test::shader_assets());
    viewer.resize(extent, extent);
    verify_surface_models(viewer);
    verify_volume(viewer);
}
