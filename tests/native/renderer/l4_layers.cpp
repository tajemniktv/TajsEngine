#include "engine/platform/hdr_image.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <cmath>
#include <iostream>
#include <numbers>

namespace {
using namespace tajs;
using namespace tajs::renderer;
constexpr double pi = std::numbers::pi;
using Rgb = std::array<double, 3>;

// Normal view, unit Charlie roughness and alpha=1/4 coat. Integrate
// outgoing cosine directly. No renderer albedo tables enter the oracle.
double charlie_lambda(double mu) {
    auto fit = [](double x) { return 21.5473 / (1 + 3.82987 * std::pow(x, .19823)) - 1.97760 * x - 4.32054; };
    return std::exp(mu <= .5 ? fit(mu) : 2 * fit(.5) - fit(1 - mu));
}
struct Lobes {
    double coat = 0, sheen = 0, metal = 0;
};
Lobes integrate(unsigned n, double anisotropy) {
    Lobes  result;
    double ax = .25 + .75 * anisotropy * anisotropy, ay = .25;
    for (unsigned i = 0; i < n; ++i) {
        double l = (i + .5) / n;
        double h2 = (1 + l) / 2;
        double f = .04 + .96 * std::pow(1 - std::sqrt(h2), 5);
        result.sheen += .75 * std::sqrt(1 - h2) / (1 + charlie_lambda(1) + charlie_lambda(l)) / n;
        for (unsigned j = 0; j < n; ++j) {
            double phi = (j + .5) * pi / (2 * n);
            double x2 = std::pow(std::cos(phi), 2), y2 = 1 - x2;
            double den = h2 + (1 - h2) * (x2 / (ax * ax) + y2 / (ay * ay));
            double smith = 2 * l / (l + std::sqrt(l * l + (1 - l * l) * (x2 * ax * ax + y2 * ay * ay)));
            double energy = smith / (2 * ax * ay * den * den * n * n);
            result.metal += energy;
            result.coat += f * energy;
        }
    }
    return result;
}

TEST(RendererL4LayersGpu, UniformField) {
    graphics::Device   device(test::validation());
    Renderer           viewer(device, test::shader_assets());
    constexpr unsigned side = 17;
    viewer.resize(side, side);
    scene::RenderWorldSnapshot world;
    world.camera.position = {0, 0, -6};
    core::LinearImage image{.width = 16, .height = 8, .pixels = std::vector<float>(16 * 8 * 4, 1.F)};
    world.environment.encoded = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(image));
    constexpr double incident = 1 + 1. / 256; // RGBE bin midpoint
    auto&            m = world.sections.emplace_back(test::section(1)).material;
    FrameOptions     frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.direct_diffuse = frame.direct_specular = frame.surface_emission = frame.participating_media = false;
    frame.transmission = true;
    auto isotropic = integrate(512, 0);
    auto stretched = integrate(512, .75);
    EXPECT_NEAR(stretched.metal, integrate(256, .75).metal, .0001);
    EXPECT_NEAR(isotropic.coat, integrate(256, 0).coat, .0001);
    for (auto primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        primary.apply(frame);
        auto measure = [&]() {
            test::publish(viewer, world, frame.software_primary());
            select_frame_output(frame, Output::Lighting);
            viewer.draw(world.camera, frame);
            EXPECT_TRUE(viewer.frame_plan().available());
            EXPECT_TRUE(primary.matches(viewer.frame_plan()));
            auto capture = viewer.capture_linear(Output::Lighting);
            Rgb  values{};
            for (unsigned k = 0; k < 3; ++k)
                values[k] = capture.pixels.at(4 * (side * side / 2) + k) / incident;
            return values;
        };
        auto check = [&](Rgb expected, double tolerance) {
            auto actual = measure();
            for (unsigned k = 0; k < 3; ++k)
                EXPECT_NEAR(actual[k], expected[k], tolerance) << k;
        };
        m = {};
        m.metallic = 0;
        m.roughness = .5F;
        m.specular_factor = 0;
        m.base_color = {.25F, .5F, .75F};
        m.coat_roughness = .5F;
        m.sheen_roughness = 1;
        for (unsigned mask = 0; mask < 4; ++mask) {
            SCOPED_TRACE(mask);
            m.coat = (mask & 1) ? 1.F : 0.F;
            m.sheen_color = {(mask & 2) ? .5F : 0.F, 0, 0};
            // Mean incoming Schlick crossing against the projected hemisphere.
            double substrate = (mask & 1) ? .96 * .96 * 20 / 21 : 1;
            double coat = (mask & 1) ? isotropic.coat : 0;
            double sheen = (mask & 2) ? .5 * isotropic.sheen : 0;
            Rgb    expected{};
            for (unsigned k = 0; k < 3; ++k)
                expected[k] = coat + substrate * ((k + 1) * .25 * (1 - sheen) + (k == 0 ? sheen : 0));
            check(expected, .002);
        }
        m.coat = 0;
        m.sheen_color = {};
        m.diffuse_transmission_color = {1, .5F, .25F};
        m.diffuse_transmission = .5F;
        check({.625, .5, .5}, .001);
        m.diffuse_transmission = 0;
        m.base_color = {1, 1, 1};
        m.metallic = 1;
        m.specular_factor = 1;
        m.anisotropy = 0;
        check({isotropic.metal, isotropic.metal, isotropic.metal}, .001);
        m.anisotropy = .75F;
        auto actual = measure();
        std::cout << "Layer anisotropic measured=" << actual[0] << " independent=" << stretched.metal
                  << " error=" << actual[0] - stretched.metal << '\n';
        for (double value : actual)
            EXPECT_NEAR(value, stretched.metal, .001);
        m.anisotropy_rotation = float(pi / 2);
        check({stretched.metal, stretched.metal, stretched.metal}, .001);
        m.anisotropy_rotation = 0;
        m.anisotropy = 0;
        m.roughness = 1;
        auto rough = measure();
        // Without absorption, all missing white-furnace power is the
        // residual that a conservative multiple-scattering model would need.
        std::cout << "Layer rough metal missing power=" << 1 - rough[0] << '\n';
        for (double value : rough)
            EXPECT_NEAR(1 - value, std::log(2.), .001);
    }
}
} // namespace
