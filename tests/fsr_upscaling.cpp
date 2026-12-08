#include "render_fixture.h"
#include "engine/graphics/shaders/fsr_api.h"
#include "engine/platform/png.h"

#include <cmath>
#include <iostream>
#include <ranges>
#include <stdexcept>

namespace {
using namespace tajs;
void require(bool condition, char const* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void verify(graphics::Device& device, std::filesystem::path const& shaders) {
    renderer::Renderer view(device, shaders);
    view.resize(192U, 128U);
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    auto object = test::section(1U);
    object.material.unlit = true;
    object.material.base_color = {.2F, .4F, .7F};
    test::set_scale(object, {3, 3, .2F});
    world.sections.push_back(object);
    static_cast<void>(test::publish(view, world, true));
    renderer::FrameOptions frame{};
    frame.ambient_occlusion = false;
    frame.temporal_antialiasing = true;
    frame.fsr_quality = 2U;
    frame.fsr_sharpness = 0;
    view.draw(world.camera, frame);
    auto const initial = view.upscaling_status();
    require(initial.effective_quality == 2U && !initial.provider.empty(), "The FSR provider did not execute.");
    require(initial.render_width < initial.display_width && initial.render_height < initial.display_height,
            "Quality mode must reduce actual render resolution while preserving the display extent.");
    require(view.frame_plan().executes(renderer::Stage::Upscaling) && !view.frame_plan().executes(renderer::Stage::Reconstruction),
            "TAA and FSR must not accumulate the same image twice.");
    for (unsigned count = 0; view.temporal_pending() && count <= initial.jitter_phases; ++count)
        view.draw(world.camera, frame);
    require(!view.temporal_pending(), "A stationary FSR view must settle after its bounded jitter cycle.");
    auto const color = view.capture_linear();
    require(color.width == 192U && color.height == 128U && view.capture().size() == 192U * 128U * 4U,
            "Linear and display capture must use reconstructed display dimensions.");
    require(std::ranges::all_of(color.pixels, [](float value) { return std::isfinite(value); }), "FSR produced a non-finite sample.");
    auto const center = (64U * color.width + 96U) * 4U;
    for (unsigned channel = 0; channel < 3U; ++channel) {
        std::array const expected{.2F, .4F, .7F};
        require(std::abs(color.pixels[center + channel] - expected[channel]) < .025F,
                "FSR must preserve uniform scene-linear radiance without an extra gamma or exposure conversion.");
    }
    auto const resets = view.upscaling_status().resets;
    for (unsigned step = 0; step < 3U; ++step) {
        world.camera.position.x += .03F;
        view.camera_moved();
        view.draw(world.camera, frame);
    }
    require(view.upscaling_status().resets == resets, "Continuous camera motion must retain FSR reprojection history.");
    view.resize(197U, 133U);
    view.draw(world.camera, frame);
    require(view.upscaling_status().resets == resets + 1U && view.capture().size() == 197U * 133U * 4U,
            "Odd-size resize must replace reconstruction resources and reset history exactly once.");
    auto const reflection_resets = view.upscaling_status().resets;
    world.camera.reflected_y = true;
    view.draw(world.camera, frame);
    require(view.upscaling_status().resets == reflection_resets + 1U,
            "Changing camera film reflection must reset FSR history exactly once.");
    view.draw(world.camera, frame);
    require(view.upscaling_status().resets == reflection_resets + 1U, "A stable reflected camera must retain its FSR history.");
    world.camera.far_distance_m = 0.0F;
    view.draw(world.camera, frame);
    require(view.upscaling_status().effective_quality == 2U, "Infinite forward-Z projection must remain supported.");

    // Presentation inputs remain available at native resolution without FSR
    // upscaling. TAA jitter is forwarded in the provider's pixel convention.
    frame.fsr_quality = 0U;
    frame.frame_generation = true;
    view.draw(world.camera, frame, renderer::FrameExecution::Wait, &world.sections.front().bounds);
    auto const generated = view.frame_generation_inputs();
    require(generated && generated->depth && generated->motion && generated->render_width == 197U && generated->display_width == 197U &&
                !generated->depth_inverted && generated->depth_infinite,
            "Native-resolution frame generation needs real forward-Z depth and motion resources.");
    require(generated->camera_up[1] == -1.F && generated->camera_right[0] == 1.F && generated->camera_forward[2] == 1.F,
            "Frame generation must receive the actual reflected film up direction without changing right or forward.");
    world.camera.reflected_y = false;
    view.draw(world.camera, frame);
    require(view.frame_generation_inputs()->reset && view.frame_generation_inputs()->camera_up[1] == 1.F,
            "Native-resolution presentation inputs must reset when reflected film orientation changes.");
    view.draw(world.camera, frame);
    require(!view.frame_generation_inputs()->reset, "Stable presentation inputs must not keep resetting after a reflection change.");
    require(view.hudless_texture().resource && view.overlay_texture().resource,
            "Frame generation must separate scene color from viewport overlays.");
    auto const overlay = device.read_rgba(*view.overlay_texture().resource, renderer::PreviewTexture::state);
    require(std::ranges::any_of(overlay | std::views::drop(3U) | std::views::stride(4U), [](auto alpha) { return alpha == 0; }),
            "The viewport overlay must retain a transparent background.");
    frame.fsr_quality = 2U;
    frame.temporal_antialiasing = false;
    view.draw(world.camera, frame);
    require(view.frame_generation_inputs()->render_width < 197U,
            "Frame generation must consume the actual reduced rendering resolution when upscaling resumes.");
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.far_distance_m = 250.0F;
    view.draw(world.camera, frame);
    require(view.frame_plan().reconstruction.fallback == renderer::FrameFallback::OrthographicUpscaling &&
                view.upscaling_status().effective_quality == 0U && !view.frame_generation_inputs(),
            "Unsupported projection must report a full-resolution fallback and disable incompatible presentation inputs.");
    device.wait_idle();
    std::cout << "FSR " << initial.provider
              << ": HDR reconstruction, history, resize, reflected film, infinite depth and native/upscaled presentation inputs passed.\n";
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2)
            throw std::invalid_argument("Provide the shader directory.");
        if (!graphics::FsrApi::instance().available()) {
            std::cout << graphics::FsrApi::instance().error() << '\n';
            return 77;
        }
        bool warp = true;
        auto validation = graphics::ValidationMode::Api;
        for (int i = 2; i < argc; ++i) {
            std::wstring_view argument(argv[i]);
            if (argument == L"--hardware")
                warp = false;
            if (argument == L"--gpu-validation")
                validation = graphics::ValidationMode::Gpu;
        }
        graphics::Device device(warp, validation);
        verify(device, argv[1]);
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
