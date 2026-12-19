#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"

#include <array>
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
} // namespace
