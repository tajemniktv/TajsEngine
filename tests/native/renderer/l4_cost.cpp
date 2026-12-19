#include "engine/graphics/diagnostics/options.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/emitters/environment_filter.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/materials/environment_ggx.h"
#include "tests/support/frame_measurement.h"
#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <array>
#include <chrono>
#include <iostream>

namespace {
using namespace tajs;
using namespace renderer;

struct DiagnosticsScope {
    graphics::GraphicsDiagnosticsOptions prior = graphics::graphics_diagnostics_options();
    DiagnosticsScope() {
        auto options = prior;
        options.gpu_timestamps = true;
        options.ray_counters = false;
        graphics::configure_graphics_diagnostics(options);
    }
    ~DiagnosticsScope() { graphics::configure_graphics_diagnostics(prior); }
};

TEST(RendererL4CostGpu, EnvironmentResponse) {
    DiagnosticsScope scope;
    graphics::Device device(test::validation());
    if (!device.timestamp_frequency())
        GTEST_SKIP() << "GPU timestamps unavailable";
    using Clock = std::chrono::steady_clock;
    auto        elapsed = [](Clock::time_point begin) { return std::chrono::duration<double, std::milli>(Clock::now() - begin).count(); };
    auto        resources = std::make_shared<RenderResources>(device);
    auto        start = Clock::now();
    auto const& texture = resources->environment_ggx();
    auto        first = elapsed(start);
    ASSERT_TRUE(texture.resource);
    auto desc = texture.resource->GetDesc();
    auto bytes = device.native().GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    ASSERT_EQ(resources->environment_ggx().resource.Get(), texture.resource.Get());
    std::array<double, 5> uploads{}, integration{};
    for (unsigned i = 0; i < uploads.size(); ++i) {
        RenderResources another(device);
        start = Clock::now();
        auto const& copy = another.environment_ggx();
        uploads[i] = elapsed(start);
        ASSERT_TRUE(copy.resource);
        start = Clock::now();
        auto table = integrate_environment_ggx();
        integration[i] = elapsed(start);
        ASSERT_EQ(table.width, desc.Width);
        ASSERT_EQ(table.height, desc.Height);
    }
    // The first request includes process-static integration only in a fresh test process.
    std::cout << "L4 GGX allocation_bytes=" << bytes << " first_ms=" << first << " integration_p50_ms=" << test::percentile(integration, .5)
              << " upload_p50_ms=" << test::percentile(uploads, .5) << '\n';

    Renderer view(device, test::shader_assets(), resources);
    view.resize(1920, 1080);
    scene::RenderWorldSnapshot world;
    world.camera.position = {0, 0, -6};
    auto& box = world.sections.emplace_back(test::section(1));
    test::set_scale(box, {16, 10, 1});
    box.material.roughness = .5F;
    box.material.metallic = .5F;
    test::publish(view, world, false);
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false};
    frame.direct_diffuse = frame.direct_specular = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Environment;
    frame.visible_background = false;
    // Toggle the complete specular response, including reflection direction
    // and incident field. This does not isolate a single texture instruction.
    for (int highlights : {-1, 0, 4, 16}) {
        bool hdr = highlights >= 0;
        if (hdr) {
            core::LinearImage image{.width = 512, .height = 256, .pixels = std::vector<float>(512 * 256 * 4, 1.F)};
            for (unsigned y = 0; y < image.height; ++y)
                for (unsigned x = 0; x < image.width; ++x)
                    image.pixels[4 * (y * image.width + x)] = float(x) / image.width;
            for (int i = 0; i < highlights; ++i)
                image.pixels[4 * (128 * 512 + 16 * i)] = 4096;
            world.environment.encoded = std::make_shared<std::vector<std::uint8_t> const>(platform::encode_radiance_hdr(image));
            auto begin = Clock::now();
            auto resident = resources->environment(world.environment.encoded, {});
            auto cold = elapsed(begin);
            ASSERT_TRUE(resident->filtered.resource);
            ASSERT_EQ(resident->peak_count, unsigned(highlights));
            auto desc_lobes = resident->filtered.resource->GetDesc();
            begin = Clock::now();
            auto cached = resources->environment(world.environment.encoded, {});
            auto reuse = elapsed(begin);
            ASSERT_EQ(cached, resident);
            std::array<double, 5> filter{};
            for (auto& ms : filter) {
                unsigned count = 0;
                auto     scratch = image;
                begin = Clock::now();
                auto lobes = filter_environment(scratch, count);
                EXPECT_EQ(count, unsigned(highlights));
                ms = elapsed(begin);
                ASSERT_EQ(lobes.height, desc_lobes.Height);
            }
            std::cout << "HDR filter peaks=" << highlights
                      << " allocation_bytes=" << device.native().GetResourceAllocationInfo(0, 1, &desc_lobes).SizeInBytes
                      << " first_ms=" << cold << " reuse_ms=" << reuse << " filter_p50_ms=" << test::percentile(filter, .5) << '\n';
            test::publish(view, world, false);
        }
        auto sample = [&](bool specular) {
            frame.specular_indirect = specular ? scene::SpecularIndirect::Environment : scene::SpecularIndirect::Off;
            view.draw(world.camera, frame);
            auto completed = view.latest_completed_frame();
            test::require(completed && completed->frame_id == view.last_recorded_frame_id() && completed->plan.available() &&
                              completed->plan.effective.specular_indirect == frame.specular_indirect &&
                              completed->plan.executes(Stage::Lighting),
                          "Missing expected environment lighting frame");
            return test::frame_cost(*completed);
        };
        for (unsigned i = 0; i < 32; ++i)
            sample(i % 2 != 0);
        constexpr unsigned        pairs = 64;
        std::array<double, pairs> off{}, on{}, delta{}, total{};
        for (unsigned i = 0; i < pairs; ++i) {
            bool        first_on = i % 2 != 0;
            auto        a = sample(first_on);
            auto        b = sample(!first_on);
            auto const& enabled = first_on ? a : b;
            auto const& disabled = first_on ? b : a;
            off[i] = disabled.pass_ms[static_cast<unsigned>(Stage::Lighting)];
            on[i] = enabled.pass_ms[static_cast<unsigned>(Stage::Lighting)];
            delta[i] = on[i] - off[i];
            total[i] = enabled.total_ms - disabled.total_ms;
        }
        ASSERT_GT(test::percentile(on, .5), 0);
        ASSERT_GT(test::percentile(off, .5), 0);
        for (double p : {.05, .5, .95})
            std::cout << "L4 GGX 1080p peaks=" << highlights << " p=" << p << " lighting_off_ms=" << test::percentile(off, p)
                      << " lighting_on_ms=" << test::percentile(on, p) << " paired_lighting_delta_ms=" << test::percentile(delta, p)
                      << " paired_frame_delta_ms=" << test::percentile(total, p) << '\n';
    }
}
} // namespace
