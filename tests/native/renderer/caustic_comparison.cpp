#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/renderer/transport/photon_caustics.h"

#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>

namespace {
using namespace tajs;
using test::require;
using Clock = std::chrono::steady_clock;
constexpr unsigned side = 16, trials = 8, target_batches = 16;
constexpr auto     budget = std::chrono::milliseconds(100);
using Image = std::array<double, side * side>;

// Delta light -> two normal-incidence refractions -> Lambertian -> eye.
// The field of view, including the photon filter, is strictly inside the
// slab footprint. No directly lit receiver is visible. Stop at two glass
// events on both sides, excluding internal round trips and diffuse returns.
constexpr double exact = .96 * .96;
scene::RenderWorldSnapshot slab_world() {
    auto world = test::world();
    world.environment.strength = 0;
    world.camera.position = {0, 0, 1.5F};
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.orthographic_width_m = world.camera.orthographic_height_m = 1.5F;
    auto& light = world.lights.front().properties;
    light.direction = {0, 0, -1};
    light.color = {1, 1, 1};
    light.intensity = DirectX::XM_PI;
    light.shadows = true;
    auto receiver = test::section(1);
    test::set_scale(receiver, {2, 2, .125F});
    test::set_translation(receiver, {0, 0, 2.0625F});
    receiver.material.base_color = {1, 1, 1};
    receiver.material.specular_factor = 0;
    world.sections.push_back(receiver);
    auto glass = test::section(2);
    test::set_scale(glass, {2, 2, 1});
    test::set_translation(glass, {0, 0, .5F});
    glass.material.base_color = {1, 1, 1};
    glass.material.roughness = 0;
    glass.material.transmission = 1;
    glass.material.index_of_refraction = glass.material.interface_ior = 1.5F;
    world.sections.push_back(glass);
    return world;
}

Image radiance(core::LinearImage const& image) {
    require(image.width == side && image.height == side && image.pixels.size() == side * side * 4, "Unexpected caustic image shape.");
    Image values{};
    for (unsigned i = 0; i < values.size(); ++i) {
        auto const* rgb = image.pixels.data() + 4 * i;
        require(std::isfinite(rgb[0]) && rgb[0] >= 0 && std::abs(rgb[0] - rgb[1]) < 1.e-5F && std::abs(rgb[0] - rgb[2]) < 1.e-5F,
                "Expected finite achromatic linear radiance.");
        values[i] = rgb[0];
    }
    return values;
}

Image photons(scene::RenderWorldSnapshot const& world, unsigned axis, unsigned seed) {
    auto const capture = renderer::capture_photon_caustics(
        world, {.width = side, .height = side, .photons_per_axis = axis, .max_specular_events = 2, .radius_m = .125F, .seed = seed});
    require(capture.launched == axis * axis && capture.deposited > 0 && !capture.unsupported_paths && !capture.unsupported_sections,
            "The closed slab must support a nonempty two-interface photon path.");
    return radiance(capture.image);
}

struct Trial {
    Image    image{};
    unsigned work = 0;
    double   ms = 0;
};

// Use the last complete image available at a shared wall deadline. Drop
// the crossing batch, including it in neither work nor completion latency.
Trial measure(char const* name, auto next) {
    Trial      completed;
    auto const start = Clock::now();
    for (;;) {
        Trial      current = next();
        auto const elapsed = Clock::now() - start;
        if (elapsed > budget) {
            require(completed.work > 0, std::format("{} failed to complete a batch within budget, first batch took {:.2f} ms.", name,
                                                    std::chrono::duration<double, std::milli>(elapsed).count()));
            return completed;
        }
        completed = current;
        completed.ms = std::chrono::duration<double, std::milli>(elapsed).count();
    }
}

double report(char const* name, std::array<Trial, trials> const& runs, Image const& target) {
    double energy = 0, variance = 0, mse = 0, work = 0, ms = 0;
    for (auto const& run : runs) {
        work += run.work;
        ms += run.ms;
    }
    for (unsigned i = 0; i < target.size(); ++i) {
        double mean = 0;
        for (auto const& run : runs) {
            mean += run.image[i] / trials;
        }
        energy += mean;
        for (auto const& run : runs) {
            double const residual = run.image[i] - mean;
            double const error = run.image[i] - target[i];
            variance += residual * residual / (trials - 1);
            mse += error * error / trials;
        }
    }
    energy /= target.size();
    std::cout << std::format("{}: mean work {:.1f}, last completed {:.3f} ms, mean radiance {:.7f}, relative bias {:+.6f}, "
                             "mean pixel variance {:.6g}, RMSE vs high sample {:.7f}\n",
                             name, work / trials, ms / trials, energy, energy / exact - 1, variance / target.size(),
                             std::sqrt(mse / target.size()));
    return energy;
}

TEST(RendererCausticComparisonGpu, ClosedSlab) {
    if (test::use_warp()) {
        GTEST_SKIP() << "The elapsed-time comparison requires hardware.";
    }
    auto const world = slab_world();
    Image      target{};
    for (unsigned batch = 0; batch < target_batches; ++batch) {
        auto const sample = photons(world, 256, 2000000 + batch);
        for (unsigned i = 0; i < target.size(); ++i) {
            target[i] += sample[i] / target_batches;
        }
    }
    double target_mean = 0;
    for (double value : target) {
        target_mean += value / target.size();
        // About 12k photons per filter disk across independent batches.
        ASSERT_NEAR(value, exact, .03);
    }
    ASSERT_NEAR(target_mean, exact, .005);
    graphics::Device   device(false, test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(side, side);
    renderer::FrameOptions frame;
    frame.output = renderer::Output::PathReference;
    frame.reference_bounces = 3;
    frame.reference_samples_per_frame = 2;
    frame.continuous_reference = true;
    auto const draw = [&] {
        viewer.draw(world.camera, frame);
        require(viewer.frame_plan().available(), "Path Reference unavailable.");
        return radiance(viewer.capture_linear(frame.output));
    };
    auto control = world;
    control.sections.pop_back();
    test::publish(viewer, control, true);
    for (double value : draw()) {
        ASSERT_NEAR(value, 1., .001);
    }
    test::publish(viewer, world, true);
    ASSERT_EQ(viewer.path_samples(), 0U);
    Image                     prefix = draw();
    unsigned                  seed = 0;
    std::array<Trial, trials> photon_runs{}, path_runs{};
    for (unsigned trial = 0; trial < trials; ++trial) {
        Image    mean{};
        unsigned batches = 0;
        photon_runs[trial] = measure("Photon estimator", [&] {
            auto const sample = photons(world, 64, ++seed);
            ++batches;
            for (unsigned i = 0; i < mean.size(); ++i) {
                mean[i] += (sample[i] - mean[i]) / batches;
            }
            return Trial{mean, batches * 64 * 64};
        });
        // Difference successive prefixes to use disjoint sample ranges.
        // Restarting the renderer would replay the same deterministic paths.
        unsigned const first = viewer.path_samples();
        Image const    before = prefix;
        path_runs[trial] = measure("Path Reference", [&] {
            unsigned const previous = viewer.path_samples();
            prefix = draw();
            unsigned const count = viewer.path_samples();
            require(count > previous, "Path Reference accumulation stalled.");
            Trial result{.work = count - first};
            for (unsigned i = 0; i < prefix.size(); ++i) {
                result.image[i] = (prefix[i] * count - before[i] * first) / result.work;
            }
            return result;
        });
    }
    std::cout << std::format("Closed slab, 16x16, 8 trials at 100 ms each. Analytic {:.7f}, 1048576-photon target {:.7f}.\n", exact,
                             target_mean);
    // Delta interfaces have no continuous direct BSDF. The reference's
    // straight shadow ray is blocked and misses see only the black sky.
    // A black estimate has zero variance but misses the entire signal.
    report("Path Reference (spp)", path_runs, target);
    EXPECT_NEAR(report("CPU photons (launched)", photon_runs, target), exact, .02);
}
} // namespace
