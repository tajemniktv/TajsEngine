#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;

using tajs::test::require;

void verify_reconstruction(renderer::Renderer& renderer) {
    auto world = test::world();
    world.camera.position = {0, 0, -6};
    world.lights.front().properties.direction = {0, 0, -1};
    world.lights.front().properties.intensity = 0.3F;
    auto receiver = test::section(1);
    test::set_scale(receiver, {4, 4, 0.2F});
    receiver.material.roughness = 0.8F;
    receiver.material.base_color = {0.65F, 0.45F, 0.3F};
    world.sections.push_back(receiver);
    static_cast<void>(test::publish(renderer, world, true));

    renderer::FrameOptions frame;
    frame.path_transport = true;
    frame.software_primary = true;
    frame.reference_samples = 5;
    frame.reference_bounces = 2;
    frame.reference_samples_per_frame = 3;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 3, "A path frame must add its authored sample budget.");
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 5, "The last path batch must stop exactly at the capture sample limit.");
    auto const batched = renderer.capture_linear(renderer::Output::PathReference);
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 5 && !renderer.frame_plan().executes(renderer::Stage::Reference),
            "A saturated sample budget must preserve its last image without more transport work.");
    require(renderer.capture_linear(renderer::Output::PathReference).pixels == batched.pixels,
            "Cached path output must use the latest submitted batch rather than sample-count parity.");

    renderer.reset_surface_history();
    frame.reference_samples_per_frame = 1;
    for (unsigned sample = 0; sample < frame.reference_samples; ++sample) {
        renderer.draw(world.camera, frame);
    }
    auto const sequential = renderer.capture_linear(renderer::Output::PathReference);
    for (std::size_t index = 0; index < batched.pixels.size(); ++index) {
        auto const value = sequential.pixels[index];
        require(std::isfinite(value) && std::abs(value - batched.pixels[index]) <= 0.00002F * std::max(1.0F, std::abs(value)),
                "Grouping the same sample sequence into different frame budgets must preserve accumulated radiance.");
    }

    renderer.reset_surface_history();
    frame.reference_samples_per_frame = 0.25F;
    for (unsigned index = 0; index < 17; ++index) {
        renderer.draw(world.camera, frame);
        require(renderer.path_samples() == index / 4U + 1U &&
                    renderer.frame_plan().executes(renderer::Stage::Reference) == (index % 4U == 0U),
                "A quarter sample per frame starts with a preview, advances once every four frames, and skips transport in between.");
    }
    require(renderer.capture_linear(renderer::Output::PathReference).pixels == sequential.pixels,
            "Skipped frames must preserve ping-pong history and the weights of the same sample sequence.");
    auto moved = world.camera;
    moved.position.x += 0.1F;
    renderer.draw(moved, frame);
    require(renderer.path_samples() == 1 && renderer.frame_plan().executes(renderer::Stage::Reference),
            "A new camera view must receive an immediate sample at a fractional rate.");

    renderer.reset_surface_history();
    frame.reference_samples = 4;
    frame.reference_samples_per_frame = .5F;
    for (unsigned index = 0; index < 10; ++index) {
        renderer.draw(world.camera, frame);
        require(renderer.path_samples() == std::min(4U, 1U + index / 2U) &&
                    renderer.frame_plan().executes(renderer::Stage::Reference) == (index < 8 && index % 2 == 0),
                "Half SPP/frame should show a first preview and settle at four SPP.");
    }
    renderer.reset_surface_history();
    frame.reference_samples = 1;
    frame.reference_samples_per_frame = 1.F;
    renderer.draw(world.camera, frame);
    auto const raw = renderer.capture_linear(renderer::Output::PathReference);
    auto const raw_display = renderer.capture();
    frame.reference_denoise = true;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 1 && !renderer.frame_plan().executes(renderer::Stage::Reference) &&
                renderer.frame_plan().executes(renderer::Stage::Denoise),
            "Enabling display denoising must use existing raw samples without restarting or advancing transport.");
    require(renderer.capture_linear(renderer::Output::PathReference).pixels == raw.pixels,
            "Display denoising must never feed its filtered radiance back into raw path accumulation.");
    require(renderer.capture() != raw_display, "The enabled denoiser must actually filter a noisy path display.");
    frame.reference_denoise = false;
    renderer.draw(world.camera, frame);
    require(renderer.path_samples() == 1 && renderer.capture() == raw_display,
            "Disabling denoising must recover the exact unfiltered display from the retained raw history.");
    frame.reference_denoise = true;
    frame.output = renderer::Output::PathReference;
    renderer.draw(world.camera, frame);
    require(!renderer.frame_plan().executes(renderer::Stage::Denoise) && renderer.capture() == raw_display,
            "The temporary reference output must expose raw transport even when the project's normal path display is denoised.");
}
} // namespace

TEST(RendererPathReconstructionGpu, Contracts) {
    bool               warp = tajs::test::use_warp();
    auto               validation = tajs::test::validation();
    graphics::Device   device(warp, validation);
    renderer::Renderer renderer(device, tajs::test::shader_assets());
    renderer.resize(41, 31);
    verify_reconstruction(renderer);
    device.wait_idle();
}
