#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/geometry/render_resources.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using test::require;
using platform::LinearImage;

constexpr unsigned   width = 160, height = 96, pixels = width * height;
constexpr unsigned   budget = pixels / 2, hold = 8;
constexpr std::array poses{"bright-edge", "moving-mirror", "foliage", "cut", "light-off"};
constexpr unsigned   frames = unsigned(poses.size()) * hold;

auto leaves() {
    // Thin, staggered opaque leaflets on a transparent TGA card.
    auto               image = std::make_shared<assets::ImageAsset>();
    constexpr unsigned side = 32;
    image->encoded.resize(18 + side * side * 4);
    image->encoded[2] = 2;
    image->encoded[12] = image->encoded[14] = side;
    image->encoded[16] = 32;
    image->encoded[17] = 0x28;
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned x = 0; x < side; ++x) {
            auto* p = image->encoded.data() + 18 + (y * side + x) * 4;
            p[0] = 32;
            p[1] = 190;
            p[2] = 55;
            p[3] = (y + x / 2) % 6 < 3 || x % 16 == 0 ? 255 : 0;
        }
    }
    return image;
}

auto scene_at(unsigned pose) {
    auto world = test::world();
    world.camera.position = {pose >= 3 ? .85F : 0.F, 0, 0};
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.intensity = pose == 4 ? 0.F : 1.F;
    auto box = [&](unsigned id, DirectX::XMFLOAT3 center, DirectX::XMFLOAT3 scale, float roughness) -> auto& {
        auto& section = world.sections.emplace_back(test::section(id));
        test::set_translation(section, center);
        test::set_scale(section, scale);
        section.material.roughness = roughness;
        return section.material;
    };
    // A continuous glossy backdrop keeps even holes in the card eligible.
    box(1, {0, 0, 3}, {20, 20, .1F}, .62F).metallic = .25F;
    box(2, {pose ? .35F : -.45F, 0, 2}, {2, 1.5F, .05F}, .06F).metallic = .95F;
    auto&             card = box(3, {pose >= 2 ? .4F : -.55F, .1F, 1.5F}, {.65F, .95F, .01F}, .55F);
    static auto const texture = leaves();
    card.base_color_texture.image = texture;
    card.alpha_cutoff = .5F;
    // The edge is visible only in reflections.
    box(4, {3, 0, -2}, {6, 8, .1F}, .8F).emission = {8.F, 3.F, .5F};
    return world;
}

FrameOptions settings() {
    FrameOptions options;
    options.technique = Technique::Off;
    options.ambient_occlusion = false;
    options.temporal_antialiasing = true;
    options.specular_indirect = scene::SpecularIndirect::RayTraced;

    options.diffuse_indirect = scene::DiffuseIndirect::Probes;
    options.probe_spacing = 1.F;
    options.probe_radius = 4.F;
    options.probe_updates_per_frame = 80;
    options.indirect_ray_budget = budget;
    return options;
}

template <class Visit> void replay(Renderer& view, FrameOptions options, Visit visit) {
    view.resize(width, height);
    for (unsigned i = 0; i < frames; ++i) {
        auto const pose = i / hold;
        auto       world = scene_at(pose);
        if (i % hold == 0) {
            test::publish(view, world, true);
            if (pose == 3) {
                view.reset_surface_history();
            }
        }
        view.draw(world.camera, options, FrameExecution::Wait);
        auto const frame = view.latest_completed_frame();
        require(frame && frame->status == diagnostics::Status::Valid && frame->frame_id == view.last_recorded_frame_id(),
                "Missing completed draw");
        auto const& plan = frame->plan;
        require(frame->render_width == width && frame->render_height == height && plan.available() && plan.uses_probes &&
                    plan.effective.specular_indirect == scene::SpecularIndirect::RayTraced && plan.executes(Stage::Reconstruction) &&
                    plan.indirect.redistributes_reflections == options.adaptive_reflections &&
                    plan.effective.reflection_allocation_mask == options.reflection_allocation_mask,
                "Unexpected sampling provider, resolution or diagnostic variant");
        visit(i, *frame);
    }
}

struct Sample {
    std::array<double, 3>      timings{};
    LinearImage                uninstrumented;
    double                     ms = 0, rmse = 0, flicker = 0, ghost = 0, energy = 0, target = 0;
    unsigned                   nearest = 0, visibility = 0, probes = 0, issued = 0, moved = 0, valid = 0;
    std::vector<std::uint32_t> mask;
};

using Series = std::array<Sample, frames>;

void measure(Sample& sample, LinearImage const& output, LinearImage const& target, LinearImage const& old_target,
             std::vector<double>& previous_error, bool transition) {
    require(output.pixels.size() == pixels * 4 && target.pixels.size() == pixels * 4, "Unexpected readback size");
    double changed = 0;
    for (unsigned i = 0; i < pixels * 4; ++i) {
        if (i % 4 == 3) {
            continue;
        }
        double const actual = output.pixels[i], expected = target.pixels[i];
        double const error = actual - expected;
        sample.energy += actual;
        sample.target += expected;
        sample.rmse += error * error;
        // Remove the full-rate temporal response (including legitimate motion).
        if (!transition) {
            auto const delta = error - previous_error[i];
            sample.flicker += delta * delta;
        }
        previous_error[i] = error;
        // Residual in the direction of the previous settled pose, limited to
        // the size of the transition. A value of one means a full stale frame.
        double const step = old_target.pixels[i] - expected;
        sample.ghost += std::clamp(error * step, 0., step * step);
        changed += step * step;
    }
    sample.energy /= 3 * pixels;
    sample.target /= 3 * pixels;
    sample.rmse = std::sqrt(sample.rmse / (3 * pixels));
    sample.flicker = std::sqrt(sample.flicker / (3 * pixels));
    sample.ghost = changed > 0 ? sample.ghost / changed : 0;
    require(std::isfinite(sample.rmse) && sample.target > 0, "Invalid reconstructed radiance");
}

void capture(Renderer& view, CompletedRenderFrame const& frame, Sample& sample, Sample const* control, std::vector<unsigned>& missed,
             std::filesystem::path const& path, LinearImage const& output) {
    auto const& counters = frame.ray_counters;
    auto const& work = frame.plan.indirect;
    require(counters.status == diagnostics::Status::Valid && counters.reflection_allocation.size() == pixels && work.reflection_requests &&
                work.reflection_queries,
            "Missing reflection counters or mask");
    sample.mask = counters.reflection_allocation;
    sample.nearest = counters.values[0];
    sample.visibility = counters.values[1];
    sample.issued = *work.reflection_queries;
    sample.probes = work.probe_queries;
    EXPECT_EQ(sample.nearest, sample.issued);
    EXPECT_LE(sample.issued, work.reflection_slots);
    EXPECT_EQ(sample.visibility, 0U);
    EXPECT_EQ(sample.probes + work.reflection_slots, budget);
    if (control) {
        EXPECT_EQ(control->issued, sample.issued);
        EXPECT_EQ(control->probes, sample.probes);
    }
    auto const  diffuse = view.capture_linear(Output::ProbeDiffuse);
    auto const  glossy = view.capture_linear(Output::Reflections);
    auto        guide = view.capture_linear(Output::MotionVectors);
    LinearImage allocation{width, height, std::vector<float>(pixels * 4)};
    unsigned    eligible = 0, issued = 0;
    for (unsigned p = 0; p < pixels; ++p) {
        auto const mask = sample.mask[p];
        bool const candidate = (mask & 1U) != 0, uniform = (mask & 2U) != 0, selected = (mask & 4U) != 0, valid = (mask & 8U) != 0;
        eligible += candidate;
        issued += selected;
        sample.moved += selected && !uniform;
        sample.valid += valid;
        require(!selected || candidate, "Issued an ineligible ray");
        require(!candidate || ((mask & 16U) != 0) == (control != nullptr), "Wrong allocation shader");
        require(!(mask & 32U) || selected, "Protected slot was donated");
        if (control) {
            require((control->mask[p] & 3U) == (mask & 3U), "Changed baseline eligibility or slots");
        } else {
            require(uniform == selected, "Uniform allocation deviated from the scheduled interval");
        }
        // Each candidate owns at least one of two consecutive uniform turns.
        if (!candidate || selected) {
            missed[p] = 0;
        } else {
            missed[p] += work.reflection_slots;
            require(missed[p] < 2 * pixels, "Continuously eligible receiver starved for two sweeps");
        }
        // PFM omits alpha. Keep projection validity, accepted history and eligibility in RGB.
        guide.pixels[4 * p] = guide.pixels[4 * p + 3];
        guide.pixels[4 * p + 1] = valid ? 1.F : 0.F;
        guide.pixels[4 * p + 2] = candidate ? 1.F : 0.F;
        allocation.pixels[4 * p] = uniform ? 1.F : 0.F;
        allocation.pixels[4 * p + 1] = selected ? 1.F : 0.F;
        allocation.pixels[4 * p + 2] = float(mask >> 16U) / 65535.F;
    }
    EXPECT_EQ(eligible, *work.reflection_requests);
    EXPECT_EQ(issued, sample.issued);
    EXPECT_GT(issued, 0U);
    if (!frame.plan.temporal_history_used) {
        EXPECT_EQ(sample.valid, 0U);
    }
    std::filesystem::create_directories(path);
    platform::write_pfm(path / "diffuse.pfm", diffuse);
    platform::write_pfm(path / "specular.pfm", glossy);
    platform::write_pfm(path / "guides.pfm", guide);
    platform::write_pfm(path / "allocation.pfm", allocation);
    platform::write_pfm(path / "reconstructed.pfm", output);
}

void report(std::filesystem::path const& path, std::array<Series, 2> const& runs) {
    std::ofstream csv;
    csv.exceptions(std::ios::badbit | std::ios::failbit);
    csv.open(path / "comparison.csv");
    csv << "mode,pose,adaptive,frames,deadline_ms,elapsed_ms,probe_queries,reflection_queries,visibility_queries,"
           "moved,valid,rmse,flicker_rms,stale_fraction,mean_rgb,full_rate_rgb,energy_error\n";
    for (unsigned begin = 0; begin < frames; begin += hold) {
        auto const            pose = poses[begin / hold];
        std::array<double, 2> elapsed{};
        for (unsigned arm = 0; arm < 2; ++arm) {
            for (unsigned j = begin; j < begin + hold; ++j) {
                elapsed[arm] += runs[arm][j].ms;
            }
        }
        // Both runs enter this event after the same number of preceding frames.
        // Compare last complete outputs under a shared per-event GPU deadline.
        auto const deadline = std::min(elapsed[0], elapsed[1]);
        for (bool timed : {false, true}) {
            std::array<double, 2> error{};
            for (unsigned arm = 0; arm < 2; ++arm) {
                double   spent = 0, flicker = 0;
                unsigned count = 0, probes = 0, reflections = 0, visibility = 0;
                for (unsigned j = begin; j < begin + hold; ++j) {
                    auto const& s = runs[arm][j];
                    if (timed && spent + s.ms > deadline) {
                        break;
                    }
                    spent += s.ms;
                    probes += s.probes;
                    reflections += s.issued;
                    visibility += s.visibility;
                    flicker += s.flicker * s.flicker;
                    ++count;
                    error[arm] = s.rmse;
                    csv << std::format("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n", timed ? "time" : "queries", pose, arm, count,
                                       timed ? deadline : 0., spent, probes, reflections, visibility, s.moved, s.valid, s.rmse,
                                       std::sqrt(flicker / std::max(1U, count - 1)), s.ghost, s.energy, s.target, s.energy - s.target);
                }
                require(count > 0, "No completed frame within shared deadline");
            }
            std::cout << std::format("{} {} GPU ms {:.3f}/{:.3f}, endpoint RMSE {:.7f}/{:.7f} (adaptive {})\n", pose,
                                     timed ? "equal time" : "equal queries", timed ? deadline : elapsed[0], timed ? deadline : elapsed[1],
                                     error[0], error[1],
                                     error[1] > error[0]   ? "loses"
                                     : error[1] < error[0] ? "wins"
                                                           : "ties");
        }
    }
    csv.close();
}

void check_reference(graphics::Device& device, std::shared_ptr<RenderResources> const& resources) {
    auto const                 world = scene_at(0);
    std::array<LinearImage, 3> baseline;
    for (bool adaptive : {false, true}) {
        Renderer view(device, test::shader_assets(), resources);
        view.resize(width, height);
        test::publish(view, world, true);
        auto options = settings();
        options.output = Output::PathReference;
        options.reference_samples = unsigned(baseline.size());
        options.reference_bounces = 2;
        options.adaptive_reflections = options.reflection_allocation_mask = adaptive;
        for (unsigned i = 0; i < baseline.size(); ++i) {
            view.draw(world.camera, options);
            auto const frame = view.latest_completed_frame();
            require(frame && frame->path_sample_begin == i && view.path_samples() == i + 1 && !frame->plan.effective.adaptive_reflections &&
                        !frame->plan.effective.reflection_allocation_mask,
                    "Experiment changed the progressive reference sequence");
            if (adaptive) {
                EXPECT_TRUE(view.capture_linear().pixels == baseline[i].pixels) << "Reference prefix " << i + 1;
            } else {
                baseline[i] = view.capture_linear();
            }
        }
    }
}

TEST(RendererAdaptiveReflectionsGpu, FixedQueriesAndEqualTime) {
    struct Restore {
        graphics::GraphicsDiagnosticsOptions saved = graphics::graphics_diagnostics_options();
        ~Restore() { graphics::configure_graphics_diagnostics(saved); }
    } restore;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency() || !restore.saved.gpu_timestamps) {
        GTEST_SKIP() << "Direct queue GPU timestamps unavailable";
    }
    test::TestDirectory directory;
    auto                resources = std::make_shared<RenderResources>(device);
    auto                diagnostics_options = restore.saved;
    diagnostics_options.ray_counters = false;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    std::array<Series, 2> runs{};
    // Discard one full warmup per arm. Alternate order and retain the median
    // cost of each corresponding draw, including all reconstruction passes.
    for (unsigned trial = 0; trial <= 3; ++trial) {
        for (unsigned order = 0; order < 2; ++order) {
            auto const arm = order ^ (trial & 1U);
            Renderer   view(device, test::shader_assets(), resources);
            auto       options = settings();
            options.adaptive_reflections = arm != 0;
            replay(view, options, [&](unsigned i, CompletedRenderFrame const& frame) {
                auto const ms = test::frame_cost(frame).total_ms;
                if (trial) {
                    runs[arm][i].timings[trial - 1] = ms;
                } else {
                    runs[arm][i].uninstrumented = view.capture_linear();
                }
            });
        }
    }
    // Same jitter, probe throughput and temporal resolver with every eligible
    // reflection traced. This is a sampling oracle, not ground-truth transport.
    std::array<LinearImage, frames> target;
    {
        Renderer view(device, test::shader_assets(), resources);
        auto     options = settings();
        options.indirect_ray_budget = 0;
        replay(view, options, [&](unsigned i, CompletedRenderFrame const&) {
            target[i] = view.capture_linear();
            platform::write_pfm(directory.path() / std::format("full-{}.pfm", i), target[i]);
        });
    }
    diagnostics_options.ray_counters = true;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    for (unsigned arm = 0; arm < 2; ++arm) {
        Renderer view(device, test::shader_assets(), resources);
        auto     options = settings();
        options.adaptive_reflections = arm != 0;
        options.reflection_allocation_mask = true;
        options.capture_guides = true;
        std::vector<unsigned> missed(pixels);
        std::vector<double>   previous_error(pixels * 4);
        unsigned              moved = 0, valid = 0;
        replay(view, options, [&](unsigned i, CompletedRenderFrame const& frame) {
            SCOPED_TRACE(i);
            if (i == hold * 3) {
                EXPECT_FALSE(frame.plan.temporal_history_used);
                std::ranges::fill(missed, 0U);
            }
            auto& sample = runs[arm][i];
            sample.ms = test::percentile(sample.timings, .5);
            require(sample.ms > 0, "Empty GPU interval");
            auto const output = view.capture_linear();
            // Allow two half-precision rounding steps between shader variants.
            test::require_close_images(
                output, sample.uninstrumented, 3, [](float a, float b) { return .002F * (1.F + std::max(a, b)); },
                "Diagnostic allocation changed the uninstrumented image");
            capture(view, frame, sample, arm ? &runs[0][i] : nullptr, missed,
                    directory.path() / std::format("{}-{}-{}", arm ? "adaptive" : "uniform", poses[i / hold], i % hold), output);
            auto const begin = i / hold * hold;
            measure(sample, output, target[i], target[begin ? begin - 1 : i], previous_error, i == begin);
            moved += sample.moved;
            valid += sample.valid;
        });
        EXPECT_GT(valid, pixels);
        EXPECT_EQ(moved > 0, arm != 0);
    }
    check_reference(device, resources);
    report(directory.path(), runs);
}
} // namespace
