#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/ui/d3d12_compositor.h"
#include "engine/ui/tajs_ui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
constexpr unsigned width = 96, height = 80;

void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void verify(std::filesystem::path const& shaders) {
    graphics::Device                                      device(true, graphics::ValidationMode::Api);
    ui::D3D12Compositor                                   compositor(device, shaders);
    graphics::DescriptorHeap                              rtvs(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 6);
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 6> targets;
    constexpr D3D12_CLEAR_VALUE clears[]{{.Format = graphics::Device::color_format, .Color = {1.F, .2F, .1F, 1.F}},
                                         {.Format = graphics::Device::color_format, .Color = {0.F, .25F, 0.F, .5F}},
                                         {.Format = graphics::Device::color_format, .Color = {.5F, .35F, .05F, 1.F}},
                                         {.Format = graphics::Device::color_format, .Color = {0, 0, 0, 1}},
                                         {.Format = graphics::Device::color_format, .Color = {0, 0, 0, 1}},
                                         {.Format = graphics::Device::color_format, .Color = {0, 0, 0, 0}}};
    for (unsigned index = 0; index < targets.size(); ++index) {
        targets[index] = graphics::create_texture_2d(device.native(), width, height, graphics::Device::color_format,
                                                     D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                     &clears[index], L"UI composition test");
        device.native().CreateRenderTargetView(targets[index].Get(), nullptr, rtvs.cpu(index));
    }
    auto&           initialize = device.begin();
    constexpr float scene_color[]{1.F, .2F, .1F, 1.F};
    constexpr float overlay_color[]{0.F, .25F, 0.F, .5F};
    constexpr float preview_color[]{.5F, .35F, .05F, 1.F};
    initialize.ClearRenderTargetView(rtvs.cpu(0), scene_color, 0, nullptr);
    initialize.ClearRenderTargetView(rtvs.cpu(1), overlay_color, 0, nullptr);
    initialize.ClearRenderTargetView(rtvs.cpu(2), preview_color, 0, nullptr);
    for (unsigned index = 0; index < 3; ++index) {
        graphics::Device::transition(initialize, *targets[index].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    ui::DrawList draw;
    draw.rectangle({0, 0, width, height}, {.r = .15F, .g = .2F, .b = .25F, .a = 1});
    draw.image({20, 18, 54, 44}, 1, {.x = 0, .y = 0, .width = 1, .height = 1}, {.r = 1, .g = 1, .b = 1, .a = 1}, 8.F);
    draw.rectangle({32, 32, 14, 12}, {.r = 1, .g = 1, .b = 1, .a = .6F});
    draw.text({26, 48, 32, 14}, L"FG", 10.F, {.r = .9F, .g = .9F, .b = 1, .a = 1});
    std::array const original{ui::ImageBinding{.id = 1, .resource = targets[2].Get(), .format = graphics::Device::color_format}};
    compositor.record(initialize, rtvs.cpu(3), width, height, 1.F, draw, original);
    device.submit(true);

    // Both records share a command submission. Reusing either vertex storage or
    // descriptors would overwrite the first pass before the GPU consumes it.
    auto&            split = device.begin();
    std::array const scene{ui::ImageBinding{.id = 1, .resource = targets[0].Get(), .format = graphics::Device::color_format}};
    std::array const overlay{
        ui::ImageBinding{.id = 1, .resource = targets[1].Get(), .format = graphics::Device::color_format, .premultiplied = true}};
    compositor.record(split, rtvs.cpu(4), width, height, 1.F, draw, scene, {.layer = ui::CompositionLayer::Scene, .scene_texture = 1});
    compositor.record(split, rtvs.cpu(5), width, height, 1.F, draw, overlay, {.layer = ui::CompositionLayer::Overlay, .scene_texture = 1});
    device.submit(true);
    auto const complete = device.read_rgba(*targets[3].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const background = device.read_rgba(*targets[4].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const foreground = device.read_rgba(*targets[5].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const hole = (25U + 28U * width) * 4U;
    require(foreground[(20U + 18U * width) * 4U + 3U] == 255,
            "The rounded viewport corners must retain the opaque canvas outside image coverage.");
    require(foreground[hole + 3] >= 127 && foreground[hole + 3] <= 128,
            "The viewport must remove earlier opaque canvas paint before the premultiplied overlay is drawn.");
    require(foreground[hole + 1] >= 63 && foreground[hole + 1] <= 64,
            "The overlay RGB is already premultiplied and must not be multiplied by alpha twice.");
    unsigned maximum_error = 0;
    for (std::size_t pixel = 0; pixel < complete.size(); pixel += 4) {
        float const alpha = static_cast<float>(foreground[pixel + 3]) / 255.F;
        for (unsigned channel = 0; channel < 3; ++channel) {
            auto const composed = std::lround(static_cast<float>(foreground[pixel + channel]) +
                                              static_cast<float>(background[pixel + channel]) * (1.F - alpha));
            auto const error = static_cast<unsigned>(std::abs(composed - static_cast<long>(complete[pixel + channel])));
            maximum_error = std::max(maximum_error, error);
        }
    }
    require(maximum_error <= 2, "Separately composited scene and UI must match ordinary editor composition within RGBA8 quantization.");
    device.wait_idle();
}
} // namespace

int main(int count, char** arguments) try {
    if (count != 2) {
        throw std::invalid_argument("Expected the engine shader directory.");
    }
    verify(std::filesystem::path(arguments[1]));
    std::cout << "Scene/UI split, transparent viewport and premultiplied overlay composition passed.\n";
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
