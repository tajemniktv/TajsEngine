#include "tests/support/primary_cases.h"
#include "engine/renderer/emitters/mesh_lights.h"
#include "engine/renderer/transport/path_data.h"
#include "engine/assets/absorption_spectrum.h"
#include "engine/assets/density_grid.h"
#include "tests/support/graphics.h"
#include "tests/support/path_inspection.h"
#include "tests/native/renderer/direct_light_fixture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <numbers>

namespace {
using namespace tajs;

using test::direct_light::square;

TEST(RendererMeshLights, WorldAreaAndEmittedPower) {
    auto unit_lamp = square(1, true);
    unit_lamp.material.emission = {1, 1, 1};
    auto large = unit_lamp;
    large.id = 2;
    test::set_scale(large, {-1, 2, 1});
    test::set_translation(large, {2, 3, 4});
    large.material.emission_strength = 1.5F;
    auto dark = unit_lamp;
    dark.id = 3;
    dark.material.emission_strength = 0;
    auto const lights = renderer::build_mesh_lights(std::array{unit_lamp, dark, large});
    ASSERT_EQ(lights.size(), 4U);
    EXPECT_EQ(lights[0].cdf, 0.125F);
    EXPECT_EQ(lights[1].cdf, 0.25F);
    EXPECT_EQ(lights[2].cdf, 0.625F);
    EXPECT_EQ(lights[3].cdf, 1.F);
    EXPECT_EQ(lights[3].instance, 2U);
    EXPECT_EQ(lights[3].source_triangle, 1U);
    EXPECT_EQ(lights[3].origin.x, 2.5F);
    EXPECT_EQ(lights[3].origin.y, 2.F);
    EXPECT_EQ(lights[3].origin.z, 4.F);
}

TEST(RendererMeshLights, SharedMediumSamplesKeepSeparateBoundaryTransforms) {
    // Native reload decodes a shared Bulk separately for each material.
    auto const boundary = [](scene::EntityId id, float last) {
        auto  section = square(id, true);
        auto& material = section.material;
        material.null_interface = material.medium_interface = true;
        auto grid = std::make_shared<assets::DensityGrid const>(assets::DensityGrid::Extent{1, 1, 3}, std::vector<float>{0, 1, last});
        material.medium_inside_density = std::make_shared<assets::DensityField const>(assets::DensityField{grid, section.transform});
        assets::AbsorptionSpectrum::Samples samples{};
        samples.back() = last;
        material.medium_inside_spectrum = std::make_shared<assets::AbsorptionSpectrum const>(samples);
        material.medium_inside_absorption = material.medium_inside_spectrum->rgb();
        return section;
    };
    std::array sections{boundary(1, 2.F), boundary(2, 2.F), boundary(3, 3.F)};
    test::set_translation(sections[1], {0, 0, 4});
    EXPECT_TRUE(renderer::build_path_data(sections, {}, {}).empty());
    std::array<renderer::MeshLight, 1> const emitter{};
    auto const                               only_lights = renderer::build_path_data(sections, emitter, {});
    ASSERT_EQ(only_lights.size(), 4U);
    EXPECT_EQ(only_lights.front()[0], 1U);
    auto const grids = renderer::build_path_data(sections, {}, {.grids = true});
    ASSERT_EQ(grids.size(), 1U + 3U + 3U * 4U + 2U);
    EXPECT_EQ(grids[1][2], 0U);
    auto const spectra = renderer::build_path_data(sections, {}, {.spectra = true});
    ASSERT_EQ(spectra.size(), 1U + 3U + 2U * assets::pbrt_spectrum::wavelength_count);
    EXPECT_EQ(spectra[1][0], 0U);
    auto const words = renderer::build_path_data(sections, {}, {.grids = true, .spectra = true});
    // Header, three field pointers, three placements and two distinct sample sets.
    ASSERT_EQ(words.size(), 1U + 3U + 3U * 4U + 2U * (1U + assets::pbrt_spectrum::wavelength_count));
    auto const first = words[1][0], second = words[2][0], third = words[3][0];
    ASSERT_LT(first, words.size() - 3U);
    ASSERT_LT(second, words.size() - 3U);
    ASSERT_LT(third, words.size());
    EXPECT_EQ(words[first][3], words[second][3]);
    EXPECT_NE(words[first][3], words[third][3]);
    EXPECT_FLOAT_EQ(std::bit_cast<float>(words[first + 3][3]), 0.F);
    EXPECT_FLOAT_EQ(std::bit_cast<float>(words[second + 3][3]), -4.F);
    EXPECT_NE(words[1][2], 0U);
    EXPECT_EQ(words[1][2], words[2][2]);
    EXPECT_NE(words[1][2], words[3][2]);
}

struct Estimate {
    double mean = 0;
    double variance = 0;
};

TEST(RendererDirectReservoirGpu, FreshAndReusedProposalsMatchExhaustiveVisibility) {
    using enum scene::DirectLightSampling;
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(48, 48);
    auto                   world = test::direct_light::two_banks();
    renderer::FrameOptions frame;
    frame.path_transport = true;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    frame.reference_bounces = 1;
    frame.reference_samples = 32;
    auto const estimate = [&](scene::DirectLightSampling mode, unsigned batch) {
        frame.direct_light_sampling = mode;
        frame.reference_samples_per_frame = static_cast<float>(batch);
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.frame_plan().effective.direct_light_sampling, mode);
        EXPECT_EQ(viewer.path_samples(), batch);
        for (unsigned i = batch; i < frame.reference_samples; i += batch) {
            viewer.draw(world.camera, frame);
        }
        EXPECT_EQ(viewer.path_samples(), frame.reference_samples);
        auto const image = viewer.capture_linear(frame.output);
        double     mean = 0, second = 0;
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            double const sample = image.pixels[i];
            EXPECT_EQ(image.pixels[i + 3], 1.F);
            mean += sample;
            second += sample * sample;
        }
        double const pixels = image.width * image.height;
        mean /= pixels;
        return Estimate{mean, second / pixels - mean * mean};
    };
    test::publish(viewer, world, true);
    auto const full = estimate(Exhaustive, 32);
    auto const fresh = estimate(Reservoir, 8);
    auto const reused = estimate(ReservoirReuse, 4);
    EXPECT_GT(full.mean, 0.1);
    EXPECT_NEAR(fresh.mean, full.mean, .02 * full.mean);
    EXPECT_NEAR(reused.mean, full.mean, .02 * full.mean);
    EXPECT_GT(reused.variance, full.variance + .0001);
    std::cout << "Direct mean, 32 lights, 32 spp, full " << full.mean << ", fresh " << fresh.mean << ", reused " << reused.mean
              << ". Variance " << full.variance << ", " << fresh.variance << ", " << reused.variance << ".\n";
    // The light bank used as a proposal changes on the first frame after a
    // publication. Visibility must be evaluated using the new blocker pose.
    test::direct_light::switch_banks(world);
    test::publish(viewer, world, true);
    auto const changed = estimate(ReservoirReuse, 4);
    auto const changed_full = estimate(Exhaustive, 32);
    EXPECT_NEAR(changed_full.mean, full.mean * .5, full.mean * .001);
    EXPECT_NEAR(changed.mean, changed_full.mean, .025 * changed_full.mean);
    EXPECT_NEAR(estimate(ReservoirReuse, 32).mean, changed.mean, .00001);
}

TEST(RendererMeshLightsGpu, DiffuseSquareAndBlocker) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(64, 64);
    scene::RenderWorldSnapshot world;
    world.environment.strength = 0;
    world.camera.position = {0, 0, -3};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 0.02F;
    auto receiver = square(1, false);
    receiver.material.base_color = {1, 1, 1};
    auto lamp = square(2, true);
    test::set_translation(lamp, {0.75F, 0, -1});
    test::set_scale(lamp, {0.5F, 0.5F, 1});
    lamp.material.emission = {10, 10, 10};
    world.sections = {receiver, lamp};
    test::publish(viewer, world, true);

    // Independent midpoint integral for a white Lambertian patch facing
    // a parallel area source one metre away. Both cosines equal 1/r.
    constexpr int n = 128;
    double        expected = 0;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            double const x = 0.5 + 0.5 * (i + 0.5) / n;
            double const y = -0.25 + 0.5 * (j + 0.5) / n;
            double const r2 = 1 + x * x + y * y;
            expected += 10.0 * 0.25 / (std::numbers::pi * n * n * r2 * r2);
        }
    }
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_bounces = 2;
    frame.reference_samples = 16;
    frame.reference_samples_per_frame = 16;
    auto const estimate = [&] {
        viewer.draw(world.camera, frame);
        EXPECT_EQ(viewer.path_samples(), frame.reference_samples);
        EXPECT_TRUE(viewer.frame_plan().executes(renderer::Stage::Reference));
        auto const image = viewer.capture_linear(frame.output);
        double     mean = 0, second = 0;
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            double const sample = image.pixels[i];
            mean += sample;
            second += sample * sample;
        }
        double const pixels = image.width * image.height;
        mean /= pixels;
        return Estimate{mean, second / pixels - mean * mean};
    };
    frame.path_wavefront = false;
    auto const control = estimate();
    // Disabling explicit proposals must retain the emissive continuation.
    // Re-enabling them must select a kernel with the independent light query.
    ASSERT_TRUE(viewer.latest_completed_frame());
    EXPECT_EQ(viewer.latest_completed_frame()->stage_shader(renderer::Stage::Reference),
              "TraceReferenceOpaque-compressed8-no-mesh-proposals.dxil");
    frame.mesh_light_sampling = true;
    auto const mixed = estimate();
    ASSERT_TRUE(viewer.latest_completed_frame());
    EXPECT_EQ(viewer.latest_completed_frame()->stage_shader(renderer::Stage::Reference), "TraceReferenceOpaque-compressed8.dxil");
    // 65536 paths. Allow sampling error in the rare BSDF hits and the small
    // finite receiver footprint. A duplicated light contribution fails both.
    EXPECT_NEAR(control.mean, expected, 0.10 * expected);
    EXPECT_NEAR(mixed.mean, expected, 0.012 * expected);
    EXPECT_LT(mixed.variance, control.variance * 0.1);
    // A mesh proposal hits emission, but reaches the eye through
    // the same diffuse receiver as the BSDF continuation above.
    for (bool wave : {true, false}) {
        auto single = frame;
        single.reference_samples = single.reference_samples_per_frame = 1;
        single.path_wavefront = wave;
        single.path_pixel = std::array{32U, 32U};
        viewer.reset_surface_history();
        viewer.draw(world.camera, single);
        auto const done = viewer.latest_completed_frame();
        ASSERT_EQ(done->plan.effective.path_wavefront, wave);
        ASSERT_NO_FATAL_FAILURE(
            test::check_path_sample(*done, viewer.capture_linear(single.output), renderer::TransportTerm::IndirectDiffuse));
        EXPECT_GT(done->path_inspection->term(renderer::TransportTerm::IndirectDiffuse)[0], 0.F);
    }
    // A schedule change must execute a fresh batch. Reusing the last
    // complete result would hide lost paths in the multi-sample queues.
    frame.path_wavefront = true;
    viewer.reset_surface_history();
    auto const queued = estimate();
    ASSERT_EQ(viewer.latest_completed_frame()->stage_shader(renderer::Stage::Reference), "PathGenerate-compressed8.dxil");
    auto const mesh_dispatched = [&] {
        auto const done = viewer.latest_completed_frame();
        return std::ranges::find(done->path_kernels, "PathMeshLight-compressed8.dxil") != done->path_kernels.end();
    };
    EXPECT_TRUE(mesh_dispatched());
    EXPECT_NEAR(queued.mean, mixed.mean, 1.e-6);
    EXPECT_NEAR(queued.variance, mixed.variance, 1.e-6);
    // No next surface exists at depth one, even with proposals enabled.
    frame.reference_bounces = 1;
    EXPECT_EQ(estimate().mean, 0.0);
    EXPECT_FALSE(mesh_dispatched());
    frame.reference_bounces = 2;
    // Hide camera-visible emission and analytic lighting. The lamp must
    // still illuminate the receiver through both proposals, with the same
    // MIS weights as the complete reference.
    frame.output = renderer::Output::Lighting;
    frame.path_transport = true;
    frame.primary_visibility = tajs::scene::PrimaryVisibility::SoftwareRay;
    frame.direct_diffuse = frame.direct_specular = frame.transmission = frame.surface_emission = false;
    EXPECT_NEAR(estimate().mean, mixed.mean, 1.e-6);
    frame.mesh_light_sampling = false;
    EXPECT_NEAR(estimate().mean, control.mean, 1.e-6);
    EXPECT_FALSE(mesh_dispatched());
    frame.mesh_light_sampling = true;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    EXPECT_EQ(estimate().mean, 0.0);

    // Keep the full mixture PDF while splitting its energy. Sampling the
    // same directions with different receiver masks must partition the sum.
    world.sections.front().material.specular_factor = 1;
    test::publish(viewer, world, true);
    auto const glossy = estimate();
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    auto const diffuse = estimate();
    frame.specular_indirect = scene::SpecularIndirect::Environment;
    auto const combined = estimate();
    EXPECT_GT(glossy.mean, .001);
    EXPECT_GT(diffuse.mean, .1);
    EXPECT_NEAR(combined.mean, diffuse.mean + glossy.mean, 1.e-5);

    frame.output = renderer::Output::PathReference;
    frame.path_transport = false;
    tajs::test::visibility_buffer.apply(frame);
    world.sections.front() = receiver;
    world.sections[1].material.emission_strength = 2;
    test::publish(viewer, world, true);
    EXPECT_NEAR(estimate().mean, mixed.mean * 2, 1e-5);
    auto blocker = square(3, false);
    test::set_scale(blocker, {0.4F, 0.4F, 1});
    test::set_translation(blocker, {0.375F, 0, -0.5F});
    blocker.material.double_sided = true;
    world.sections.push_back(blocker);
    test::publish(viewer, world, true);
    EXPECT_EQ(estimate().mean, 0.0);
    world.sections = {receiver};
    test::publish(viewer, world, true);
    EXPECT_EQ(estimate().mean, 0.0);
}
} // namespace
