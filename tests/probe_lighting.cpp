#include "render_fixture.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace tajs;

constexpr unsigned width = 96U;
constexpr unsigned height = 64U;

void require(bool const condition, std::string_view const message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

double energy(platform::LinearImage const& image) {
    double sum = 0;
    require(image.width == width && image.height == height && image.pixels.size() == width * height * 4U,
            "Probe readback must contain the expected RGBA viewport.");
    for (std::size_t index = 0U; index < image.pixels.size(); ++index) {
        float const value = image.pixels[index];
        require(std::isfinite(value) && value >= 0.0F, "Partially updated and completed probe lighting must stay finite and nonnegative.");
        if (index % 4U != 3U) {
            sum += value;
        }
    }
    return sum;
}

void same_image(platform::LinearImage const& actual, platform::LinearImage const& expected, std::string_view const reason) {
    static_cast<void>(energy(actual));
    static_cast<void>(energy(expected));
    for (std::size_t index = 0U; index < actual.pixels.size(); ++index) {
        float const tolerance = 0.00002F * (1.0F + std::max(actual.pixels[index], expected.pixels[index]));
        if (std::abs(actual.pixels[index] - expected.pixels[index]) > tolerance) {
            throw std::runtime_error(std::string(reason) + " Channel " + std::to_string(index) + " was " +
                                     std::to_string(actual.pixels[index]) + ", expected " + std::to_string(expected.pixels[index]) + '.');
        }
    }
}

scene::RenderWorldSnapshot fixture() {
    scene::RenderWorldSnapshot world;
    world.camera.position = {};
    world.camera.far_distance_m = 30.0F;
    world.sections.push_back(test::section(1U));
    auto& receiver = world.sections.back();
    test::set_scale(receiver, {4.0F, 4.0F, 0.1F});
    test::set_translation(receiver, {0.0F, 0.0F, 2.0F});
    receiver.casts_shadows = false;
    receiver.material.roughness = 0.8F;
    world.sections.push_back(test::section(2U));
    auto& emitter = world.sections.back();
    test::set_scale(emitter, {6.0F, 6.0F, 0.1F});
    test::set_translation(emitter, {0.0F, 0.0F, -2.0F});
    emitter.casts_shadows = false;
    emitter.material.emission = {0.8F, 0.5F, 0.25F};
    return world;
}

renderer::FrameOptions options() {
    renderer::FrameOptions frame;
    frame.technique = renderer::Technique::RayTraced;
    frame.ambient_occlusion = false;
    frame.diffuse_probes = true;
    frame.probe_spacing = 1.0F;
    frame.probe_radius = 4.0F;
    frame.probe_updates_per_frame = 64U;
    return frame;
}

unsigned finish(renderer::Renderer& viewer, scene::Camera const& camera, renderer::FrameOptions const& frame) {
    unsigned frames = 0U;
    while (viewer.probes_pending() != 0U || viewer.temporal_pending()) {
        viewer.draw(camera, frame);
        require(++frames < 40U, "A bounded cache and temporal history must finish refining.");
    }
    return frames;
}

platform::LinearImage fresh_image(graphics::Device& device, std::filesystem::path const& assets, scene::RenderWorldSnapshot const& world,
                                  scene::Camera const& camera, renderer::FrameOptions frame) {
    renderer::Renderer fresh(device, assets);
    fresh.resize(width, height);
    static_cast<void>(test::publish(fresh, world, true));
    frame.probe_updates_per_frame = 512U;
    fresh.draw(camera, frame);
    require(fresh.probes_pending() == 0U, "A full batch must converge the fresh neighborhood in one frame.");
    static_cast<void>(finish(fresh, camera, frame));
    return fresh.capture_linear(frame.output);
}

void check_warm_edits(graphics::Device& device, std::filesystem::path const& assets, renderer::Renderer& viewer,
                      scene::RenderWorldSnapshot& world, renderer::FrameOptions frame) {
    frame.output = renderer::Output::ProbeDiffuse;
    auto const check_full = [&](std::string_view const reason) {
        static_cast<void>(test::publish(viewer, world, true));
        viewer.draw(world.camera, frame);
        require(viewer.probes_pending() == 448U, "A global radiance edit must invalidate every cell before its first bounded batch.");
        static_cast<void>(finish(viewer, world.camera, frame));
        same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, world.camera, frame), reason);
    };

    auto const before_material = viewer.capture_linear(frame.output);
    world.sections[1U].material.emission = {3.0F, 0.15F, 0.05F};
    check_full("A warm material edit must match a fresh renderer.");
    require(std::abs(energy(viewer.capture_linear(frame.output)) - energy(before_material)) > 0.01,
            "The probe fixture must respond to the edited offscreen emitter.");

    test::set_translation(world.sections[1U], {0.0F, 0.0F, -1.5F});
    static_cast<void>(test::publish(viewer, world, true));
    viewer.draw(world.camera, frame);
    require(viewer.probes_pending() > 0U && viewer.probes_pending() < 448U,
            "A bounded noncaster edit must preserve unaffected cells while refreshing the before-and-after influence.");
    static_cast<void>(finish(viewer, world.camera, frame));
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, world.camera, frame),
               "Bounded warm geometry invalidation must match a fresh renderer.");

    world.sun.color = {1.0F, 1.0F, 1.0F};
    world.sun.illuminance = 4.0F;
    world.sun.direction_to_light = {-0.2F, 0.4F, -1.0F};
    world.sun.shadows = true;
    world.sections[1U].casts_shadows = true;
    check_full("Changing light and caster settings must match a fresh renderer.");
    test::set_translation(world.sections[1U], {0.25F, 0.0F, -1.5F});
    check_full("A moved directional-light shadow caster must invalidate unbounded probe influence.");

    world.environment.strength = 0.4F;
    check_full("A warm environment edit must match a fresh renderer.");
}

void run(std::filesystem::path const& assets, bool const warp, graphics::ValidationMode const validation) {
    graphics::Device   device(warp, validation);
    renderer::Renderer viewer(device, assets);
    viewer.resize(width, height);
    auto world = fixture();
    auto frame = options();
    static_cast<void>(test::publish(viewer, world, true));

    frame.diffuse_probes = false;
    viewer.draw(world.camera, frame);
    auto const environment_fallback = viewer.capture_linear();
    require(energy(environment_fallback) > 0.01, "The fixture must have visible environment illumination.");
    frame.diffuse_probes = true;
    frame.probe_updates_per_frame = 1U;
    viewer.draw(world.camera, frame);
    require(viewer.probes_pending() == 511U, "The first one-cell GPU batch must leave the other cells pending.");
    same_image(viewer.capture_linear(), environment_fallback,
               "A visible surface with no written neighboring probes must retain its environment diffuse.");

    frame.probe_updates_per_frame = 64U;
    require(finish(viewer, world.camera, frame) == 8U, "The remaining 511 cells must converge in eight 64-cell frames.");
    frame.output = renderer::Output::ProbeDiffuse;
    viewer.draw(world.camera, frame);
    require(!viewer.frame_plan().executes(renderer::Stage::Probes) && viewer.probes_pending() == 0U,
            "A static completed grid must reuse its atlas without another update draw.");
    require(energy(viewer.capture_linear(frame.output)) > 0.01, "The fixture must produce measurable diffuse probe radiance.");
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, world.camera, frame),
               "Incremental GPU updates must converge to the same radiance as a full batch.");

    check_warm_edits(device, assets, viewer, world, frame);

    scene::Camera moved = world.camera;
    moved.position.x = 2.0F;
    viewer.draw(moved, frame);
    require(viewer.probes_pending() == 64U, "A two-cell camera move must refresh 128 cells in two bounded batches.");
    require(finish(viewer, moved, frame) == 1U, "The second moving-grid batch must complete the entering cells.");
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, moved, frame),
               "A rolling camera cache must match freshly sampled world cells.");

    scene::Camera distant = moved;
    distant.position.x = 100.0F;
    viewer.draw(distant, frame);
    require(viewer.probes_pending() == 448U, "A distant view must start a separate neighborhood.");
    static_cast<void>(finish(viewer, distant, frame));
    viewer.draw(moved, frame);
    require(viewer.probes_pending() == 0U && !viewer.frame_plan().executes(renderer::Stage::Probes),
            "Returning to the retained neighborhood must not retrace unchanged lighting.");
    same_image(viewer.capture_linear(frame.output), fresh_image(device, assets, world, moved, frame),
               "A reused second-neighborhood atlas must preserve the correct world coordinates.");

    // The temporal sequence starts from the final cache update, not older incomplete GI.
    world.environment.strength = 0.7F;
    static_cast<void>(test::publish(viewer, world, true));
    frame.output = renderer::Output::Lighting;
    frame.temporal_antialiasing = true;
    viewer.draw(moved, frame);
    static_cast<void>(finish(viewer, moved, frame));
    same_image(viewer.capture_linear(), fresh_image(device, assets, world, moved, frame),
               "Completed temporal lighting after a warm edit must match a fresh renderer.");

    frame.temporal_antialiasing = false;
    distant.position.x = 200.0F;
    viewer.draw(distant, frame);
    require(viewer.probes_pending() != 0U, "A new neighborhood must have work before probes are disabled.");
    frame.diffuse_probes = false;
    viewer.draw(distant, frame);
    require(viewer.probes_pending() == 0U, "An inactive provider must not keep the host's refinement loop alive.");
    std::cout << "Incremental GPU probes and warm/fresh radiance equivalence passed.\n";
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        bool validate = false;
        bool debug_layer = false;
        for (int index = 2; index < argc; ++index) {
            std::wstring_view const option = argv[index];
            warp &= option != L"--hardware";
            validate |= option == L"--validate";
            debug_layer |= option == L"--debug-layer";
        }
        auto const validation = validate      ? graphics::ValidationMode::Gpu
                                : debug_layer ? graphics::ValidationMode::Api
                                              : graphics::ValidationMode::Default;
        run(argv[1], warp, validation);
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
