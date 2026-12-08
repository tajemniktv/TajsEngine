#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/platform/window.h"
#include "engine/ui/d3d12_compositor.h"
#include "engine/ui/tajs_ui.h"

#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;

void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void size_window(platform::Window const& window, LONG width, LONG height) {
    RECT       rectangle{0, 0, width, height};
    auto const style = static_cast<DWORD>(GetWindowLongPtrW(window.handle(), GWL_STYLE));
    auto const extended = static_cast<DWORD>(GetWindowLongPtrW(window.handle(), GWL_EXSTYLE));
    graphics::check(AdjustWindowRectEx(&rectangle, style, FALSE, extended) ? S_OK : HRESULT_FROM_WIN32(GetLastError()),
                    "Measure frame-generation test window");
    graphics::check(SetWindowPos(window.handle(), nullptr, 0, 0, rectangle.right - rectangle.left, rectangle.bottom - rectangle.top,
                                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)
                        ? S_OK
                        : HRESULT_FROM_WIN32(GetLastError()),
                    "Size frame-generation test window");
}

int verify(std::filesystem::path const& shaders) {
    graphics::Device    device(false, graphics::ValidationMode::Api);
    ui::D3D12Compositor compositor(device, shaders);
    platform::Window    window(nullptr);
    window.title(L"TajsEngine frame-generation validation");
    size_window(window, 384, 256);
    window.show(false);
    auto surface = device.create_presentation_surface(window.handle());
    if (!surface->frame_generation_status().available) {
        std::cout << "FSR presentation unavailable: " << surface->frame_generation_status().message << '\n';
        return 77;
    }
    graphics::DescriptorHeap    rtvs(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2);
    constexpr D3D12_CLEAR_VALUE depth_clear{.Format = DXGI_FORMAT_R32_FLOAT, .Color = {.5F, 0, 0, 0}};
    constexpr D3D12_CLEAR_VALUE motion_clear{.Format = DXGI_FORMAT_R32G32_FLOAT, .Color = {0, 0, 0, 0}};
    auto depth = graphics::create_texture_2d(device.native(), 64, 64, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                             D3D12_RESOURCE_STATE_RENDER_TARGET, &depth_clear, L"FG validation depth");
    auto motion = graphics::create_texture_2d(device.native(), 64, 64, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                              D3D12_RESOURCE_STATE_RENDER_TARGET, &motion_clear, L"FG validation motion");
    device.native().CreateRenderTargetView(depth.Get(), nullptr, rtvs.cpu(0));
    device.native().CreateRenderTargetView(motion.Get(), nullptr, rtvs.cpu(1));
    graphics::FrameGenerationInput input{.depth = depth.Get(),
                                         .motion = motion.Get(),
                                         .render_width = 64,
                                         .render_height = 64,
                                         .display_width = 128,
                                         .display_height = 128,
                                         .motion_vectors_jittered = false};
    constexpr RECT                 viewport{64, 48, 192, 176};
    bool                           first = true;
    auto const                     frames = [&](unsigned count, bool enabled) {
        for (unsigned index = 0; index < count; ++index) {
            require(window.poll(), "The presentation test window closed before completion.");
            if (auto ready = surface->frame_ready_event()) {
                require(WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0, "Frame-generation pacing did not release the next frame.");
            }
            auto& commands = device.begin();
            if (first) {
                constexpr float depth_value[]{.5F, 0, 0, 0};
                constexpr float zero[]{0, 0, 0, 0};
                commands.ClearRenderTargetView(rtvs.cpu(0), depth_value, 0, nullptr);
                commands.ClearRenderTargetView(rtvs.cpu(1), zero, 0, nullptr);
                graphics::Device::transition(commands, *depth.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                graphics::Device::transition(commands, *motion.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                first = false;
            }
            input.reset = index == 0;
            if (enabled) {
                if (!surface->prepare_frame_generation(commands, input, viewport)) {
                    throw std::runtime_error(surface->frame_generation_status().message);
                }
            } else {
                surface->disable_frame_generation();
            }
            auto const   back_buffer = device.begin_back_buffer(*surface);
            auto const   extent = window.client_size();
            auto const   width = static_cast<unsigned>(extent.cx), height = static_cast<unsigned>(extent.cy);
            ui::DrawList scene;
            scene.rectangle({0, 0, static_cast<float>(width), static_cast<float>(height)}, {.r = .03F, .g = .03F, .b = .04F, .a = 1});
            scene.rectangle({64, 48, 128, 128}, {.r = .1F + .01F * static_cast<float>(index), .g = .2F, .b = .5F, .a = 1});
            compositor.record(commands, back_buffer, width, height, 1.F, scene, {});
            if (enabled) {
                auto const   ui_target = surface->begin_frame_generation_ui(commands);
                ui::DrawList overlay;
                overlay.rectangle({80, 62, 44, 10}, {.r = 1, .g = 0, .b = 0, .a = .6F});
                compositor.record(commands, ui_target, width, height, 1.F, overlay, {}, {.layer = ui::CompositionLayer::Overlay});
                require(surface->end_frame_generation_ui(commands), "Could not register the frame-generation UI layer.");
            }
            device.end_back_buffer();
            device.submit(*surface, false, true);
        }
    };
    frames(10, true);
    auto const initial = surface->frame_generation_status();
    require(initial.active && initial.generated_frames >= 2, "The proxy did not dispatch generated frames.");
    frames(2, false);
    require(!surface->frame_generation_status().active && surface->frame_generation_status().generated_frames == initial.generated_frames,
            "Disabling frame generation must stop dispatching interpolation.");
    size_window(window, 448, 288);
    auto const size = window.client_size();
    device.wait_idle();
    require(device.try_resize_surface(*surface, static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy)),
            "A retired frame-generation swapchain could not resize.");
    frames(10, true);
    auto const resized = surface->frame_generation_status();
    require(resized.generated_frames > initial.generated_frames, "Generation did not resume after swapchain resize.");
    surface->disable_frame_generation();
    surface->wait_for_presents();
    device.wait_idle();
    std::cout << "FSR proxy presentation, UI composition, disable/re-enable and resize passed: " << resized.provider
              << ", generated dispatches=" << resized.generated_frames << '\n';
    return 0;
}
} // namespace

int main(int count, char** arguments) try {
    if (count != 2)
        throw std::invalid_argument("Expected the engine shader directory.");
    return verify(std::filesystem::path(arguments[1]));
} catch (std::exception const& failure) {
    std::cerr << failure.what() << '\n';
    return 1;
}
