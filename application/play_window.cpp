#include "application/play_window.h"

#include "application/play_runtime.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/platform/window.h"
#include "engine/platform/window_worker.h"
#include "engine/platform/message_timer.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/ui/d3d12_compositor.h"

#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <exception>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::application {
std::uint64_t run_play_window(runtime::PlayPreview play, std::filesystem::path const& assets,
                              std::shared_ptr<renderer::RenderResources> const& resources, unsigned const frame_limit) {
    using namespace std::chrono;
    constexpr auto            button_count = static_cast<std::size_t>(core::PointerButton::Forward) + 1;
    bool                      closed = false;
    std::exception_ptr        input_error;
    std::bitset<button_count> captured_buttons;

    PlayRuntime      runtime(std::move(play));
    platform::Window window(nullptr, nullptr, SIZE{960, 540});
    window.set_quit_on_destroy(false);
    window.title(L"TajsPlayer - Preparing scene");

    window.set_handler([&closed](UINT const message, WPARAM, LPARAM) -> std::optional<LRESULT> {
        if (message == WM_CLOSE) {
            closed = true;
            return 0;
        }
        return std::nullopt;
    });
    window.set_ui_input(
        [&](core::InputEvent event) {
            using enum core::InputType;
            try {
                if (!runtime.input(event)) {
                    captured_buttons.reset();
                    window.set_ui_capture(false);
                }
                if (event.type == PointerCancel || event.type == FocusLost)
                    captured_buttons.reset();
                else if (event.button != core::PointerButton::None && (event.type == PointerDown || event.type == PointerUp))
                    captured_buttons.set(static_cast<std::size_t>(event.button), event.type == PointerDown);
                else
                    return true;
                window.set_ui_capture(captured_buttons.any());
            } catch (...) {
                input_error = std::current_exception();
                closed = true;
            }
            return true;
        },
        {}, {});

    auto&              device = resources->device();
    auto const&        options = runtime.options();
    auto const         surface = device.create_presentation_surface(window.handle());
    renderer::Renderer renderer(device, assets, resources, renderer::RendererLifetime::WaitForIdle, options.ray_geometry_mode,
                                options.ray_build);
    std::optional<ui::D3D12Compositor> compositor;

    auto const renderer_id = renderer.diagnostics_id();
    // The renderer may skip publications. A checkpoint starts a fresh epoch
    // even when the restored Scene and camera revision numbers match.
    std::uint64_t    submitted_epoch = 0;
    std::string_view delay;
    std::wstring     preparation_step;
    bool             renderer_focused = false;
    auto             render = [&](PlayFrame const& frame) {
        auto& view = *frame.view;
        TAJS_PROFILE_SCOPE_CATEGORY("Play render", diagnostics::Category::Render);
        auto const width = frame.width, height = frame.height;
        auto const dpi = frame.dpi;
        auto const version = frame.observation.version;
        if (view.epoch() != version.epoch)
            return;
        if (!device.try_resize_surface(*surface, width, height)) {
            delay = "Surface busy";
            return;
        }
        renderer.resize(width, height);
        renderer.set_diagnostic_context({.view_id = renderer_id,
                                         .update_id = frame.update,
                                         .camera_revision = version.motion,
                                         .publication = {version.epoch, renderer_id, version.sequence, frame.publication_id}});
        if (!view.apply(renderer, frame.observation, options))
            return;
        auto const& camera = frame.observation.camera;
        renderer.prepare(camera, options);
        auto const preparation = renderer.poll_pipelines(camera, options);
        if (preparation.state == renderer::PipelinePreparation::State::Failed)
            throw std::runtime_error(std::string(preparation.detail));
        if (preparation.state == renderer::PipelinePreparation::State::Pending) {
            delay = "Preparing pipelines";
            if (device.diagnostics_status().gpu_validation)
                preparation_step.assign(preparation.detail.begin(), preparation.detail.end());
            return;
        }
        preparation_step.clear();
        if (view.epoch() != version.epoch)
            return;
        bool const visible = !frame.hud.commands().empty();
        if (visible && !compositor)
            compositor.emplace(device, assets);
        auto const record_and_submit = [&] {
            auto& commands = device.begin();
            try {
                renderer.record(camera, options);
                auto const preview = renderer.preview_texture();
                if (!preview.resource || preview.width != width || preview.height != height) {
                    throw std::runtime_error("The rendered play frame does not match the presentation surface.");
                }
                static_assert(renderer::PreviewTexture::format == graphics::Device::color_format);
                static_assert((renderer::PreviewTexture::state & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0);
                if (visible) {
                    static_assert((renderer::PreviewTexture::state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) != 0);
                    ui::ImageBinding const image{1, preview.resource, renderer::PreviewTexture::format};
                    auto const             destination = device.begin_back_buffer(*surface);
                    compositor->record(commands, destination, width, height, dpi, frame.hud, std::span(&image, 1));
                    device.end_back_buffer();
                } else {
                    device.copy_to_back_buffer(*surface, *preview.resource);
                }
                // Present with VSync. Queue slots fence reuse of frame and HUD
                // resources, and try_resize_surface checks this surface's fence.
                device.submit(*surface, true, false);
            } catch (...) {
                if (device.is_recording()) {
                    device.cancel_recording();
                }
                throw;
            }
        };
        auto const skipped = view.submit(version, record_and_submit);
        if (!skipped)
            return;
        submitted_epoch = version.epoch;
        frame.submitted(renderer.last_recorded_frame_id(), *skipped, std::exchange(delay, {}));
    };

    platform::WindowWorker   recording("Play render");
    platform::MessageTimer   timer;
    std::uint64_t            frames = 0;
    auto const&              latest = runtime.latest();
    std::wstring             caption;
    steady_clock::time_point next_render{};
    window.show();
    try {
        while (window.poll() && !closed && window.handle()) {
            auto const now = steady_clock::now();
            diagnostics::instant("Play input poll", diagnostics::Category::Editor);
            auto const size = window.client_size();
            auto const width = static_cast<unsigned>(std::max(0L, size.cx)), height = static_cast<unsigned>(std::max(0L, size.cy));
            auto const dpi = window.dpi_scale();
            bool const ready = recording.poll();
            if (ready && submitted_epoch && std::exchange(submitted_epoch, 0) == latest->view->epoch()) {
                ++frames;
                if (frames == frame_limit)
                    break;
            }
            if (runtime.poll(width, height, dpi)) {
                if (latest->close) {
                    break;
                }
                if (latest->reset_capture) {
                    captured_buttons.reset();
                    window.set_ui_capture(false);
                }
            }
            std::shared_ptr<PlayFrame const> render_frame;
            if (ready && latest) {
                auto heading = latest->heading.empty() ? std::wstring(L"TajsPlayer") : L"TajsPlayer  |  " + latest->heading;
                if (!frames)
                    heading += preparation_step.empty() ? L" - Preparing scene" : L" - GPU validation - " + preparation_step;
                else if (!latest->notice.empty())
                    heading += L"  |  " + latest->notice;
                if (heading != caption) {
                    caption = std::move(heading);
                    window.title(caption);
                }
                if (now >= next_render && window.presentable() && width && height && width == latest->width && height == latest->height &&
                    dpi == latest->dpi) {
                    render_frame = latest;
                    next_render = now + (frames ? 1ms : 8ms);
                }
            }
            if (ready) {
                bool const foreground = tajs::platform::Window::presentable_foreground() == window.handle();
                if (render_frame || foreground != renderer_focused) {
                    recording.submit([&, foreground, frame = std::move(render_frame)] {
                        if (renderer_focused != foreground) {
                            renderer.set_viewport_focused(foreground);
                            renderer_focused = foreground;
                        }
                        if (frame)
                            render(*frame);
                    });
                }
            }
            timer.wait_until(now + 2ms);
        }
        if (input_error)
            std::rethrow_exception(input_error);
        recording.drain();
        recording.poll();
        // Report deferred validation errors before the Play surface is torn down.
        device.wait_idle();
        if (submitted_epoch && submitted_epoch == latest->view->epoch()) {
            ++frames;
        }
        runtime.drain();
    } catch (...) {
        recording.drain();
        throw;
    }
    return frames;
}
} // namespace tajs::application
