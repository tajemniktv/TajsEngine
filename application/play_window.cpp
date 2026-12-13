#include "application/play_window.h"

#include "application/play_audio.h"
#include "application/play_hud.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/runtime/play_preview.h"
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
std::uint64_t run_play_window(runtime::PlayPreview& play, std::filesystem::path const& assets,
                              std::shared_ptr<renderer::RenderResources> const& resources, HWND const owner, unsigned const frame_limit) {
    using namespace std::chrono;
    constexpr auto            button_count = static_cast<std::size_t>(core::PointerButton::Forward) + 1;
    bool                      closed = false;
    std::exception_ptr        input_error;
    std::bitset<button_count> captured_buttons;
    runtime::PlayHud          hud(play);
    PlayAudio                 audio;
    std::wstring_view         notice;
    auto                      notice_end = steady_clock::time_point{};
    bool                      title_changed = false;
    platform::Window          window(nullptr, owner, SIZE{960, 540});
    window.set_quit_on_destroy(false);
    auto const can_blend = owner && std::ranges::any_of(play.session().animation_playback(), [&](auto const& player) {
                               return player.clip_count > 1 && scene::entity_layer_active(play.session().level(), player.entity);
                           });
    auto const title = can_blend ? L"TajsEngine - Play  |  N  Next animation  |  F1  Controls"
                       : owner   ? L"TajsEngine - Play  |  F1  Controls"
                                 : L"TajsPlayer";
    window.title(std::wstring(title) + L" - Preparing scene");
    if (owner) {
        window.set_file_drop_handler([&](POINT, std::vector<std::filesystem::path> paths) {
            try {
                if (paths.size() != 1) {
                    throw std::invalid_argument("Drop one sound at a time.");
                }
                audio.start(play.session().world(), paths.front());
                notice = {};
            } catch (std::invalid_argument const&) {
                notice = L"Drop one mono PCM16 WAV up to 16 MiB";
            } catch (std::exception const&) {
                notice = L"Could not open sound or audio device";
            }
            notice_end = steady_clock::now() + 5s;
            title_changed = true;
        });
    }
    window.set_handler([&closed](UINT const message, WPARAM, LPARAM) -> std::optional<LRESULT> {
        if (message == WM_CLOSE) {
            closed = true;
            return 0;
        }
        return std::nullopt;
    });
    window.set_ui_input(
        [&](core::InputEvent const& event) {
            using enum core::InputType;
            try {
                if (event.type == KeyDown && event.key == VK_F2 && audio.playing()) {
                    audio.stop();
                    notice = {};
                    title_changed = true;
                    return true;
                }
                if (hud.input(event)) {
                    captured_buttons.reset();
                    window.set_ui_capture(hud.captured());
                    return true;
                }
                play.session().input(event);
                if (event.type == KeyDown && event.key == VK_ESCAPE && !event.repeat) {
                    closed = true;
                }
                if (event.type == PointerCancel || event.type == FocusLost) {
                    captured_buttons.reset();
                    window.set_ui_capture(false);
                } else if (event.button != core::PointerButton::None && (event.type == PointerDown || event.type == PointerUp)) {
                    captured_buttons.set(static_cast<std::size_t>(event.button), event.type == PointerDown);
                    window.set_ui_capture(captured_buttons.any());
                }
            } catch (...) {
                input_error = std::current_exception();
                closed = true;
            }
            return true;
        },
        {}, {});

    auto& device = resources->device();
    auto  options = renderer::frame_options(play.session().settings());
    options.frame_generation = false;
    auto const         surface = device.create_presentation_surface(window.handle());
    renderer::Renderer renderer(device, assets, resources, options.descriptor_binding, renderer::RendererLifetime::WaitForIdle,
                                options.ray_geometry_mode, options.ray_build);
    std::optional<ui::D3D12Compositor> compositor;
    ui::DrawList                       hud_draw;
    std::wstring_view                  previous_heading;
    std::optional<std::uint64_t>       scene_revision;
    auto                               simulation_id = diagnostics::next_id();
    auto                               camera_revision = play.session().camera_revision();
    std::uint64_t                      frames = 0;
    window.show();
    std::string_view preparation_step;
    auto             last_tick = steady_clock::now();
    constexpr auto   max_elapsed = duration_cast<nanoseconds>(100ms);
    while ((frame_limit == 0 || frames < frame_limit) && window.poll(owner != nullptr) && !closed && window.handle()) {
        auto const now = steady_clock::now();
        bool       restored = false;
        try {
            auto const action = hud.apply_checkpoint();
            if (action != runtime::PlayHud::CheckpointAction::None) {
                restored = action == runtime::PlayHud::CheckpointAction::Restore;
                notice = hud.checkpoint_feedback(action);
                notice_end = now + 2s;
                title_changed = true;
            }
        } catch (std::exception const&) {
            notice = hud.checkpoint_feedback(runtime::PlayHud::CheckpointAction::None);
            notice_end = now + 5s;
            title_changed = true;
        }
        auto& session = play.session();
        if (restored) {
            simulation_id = diagnostics::next_id();
            scene_revision.reset();
            camera_revision = session.camera_revision();
            renderer.camera_moved();
            captured_buttons.reset();
            window.set_ui_capture(false);
            last_tick = steady_clock::now();
        }
        auto const elapsed = restored ? nanoseconds::zero() : duration_cast<nanoseconds>(now - last_tick);
        if (!restored) {
            last_tick = now;
        }
        diagnostics::Id update_id = 0;
        if (frames != 0 && !restored) {
            // Some advances run no fixed steps. Others never reach a render
            // submission, for example while the window is minimized.
            auto       update = diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Scene, "Play.Simulation");
            auto const before = session.completed_fixed_ticks();
            session.advance(std::min(elapsed, max_elapsed));
            update.end = diagnostics::now();
            update_id = update.id;
            update.related_id = renderer.diagnostics_id();
            update.payload = {simulation_id, before, session.completed_fixed_ticks(), session.scene_revision()};
            update.value = static_cast<double>(session.completed_fixed_ticks() - before);
            diagnostics::set_unit(update, "fixed_ticks");
            static_cast<void>(diagnostics::record(update));
        }
        if (!notice.empty() && now >= notice_end) {
            notice = {};
            title_changed = true;
        }
        if (audio.playing() && (session.camera_revision() != camera_revision || session.scene_revision() != scene_revision)) {
            try {
                audio.update(session.world());
                title_changed |= !audio.playing();
            } catch (std::exception const&) {
                audio.stop();
                notice = L"Audio output stopped";
                notice_end = now + 5s;
                title_changed = true;
            }
        }

        auto const size = window.client_size();
        if (!window.presentable() || size.cx <= 0 || size.cy <= 0) {
            platform::Window::wait_for_events(16);
            continue;
        }
        auto const width = static_cast<unsigned>(size.cx);
        auto const height = static_cast<unsigned>(size.cy);
        if (!device.try_resize_surface(*surface, width, height)) {
            platform::Window::wait_for_events(1);
            continue;
        }
        renderer.resize(width, height);
        renderer.set_diagnostic_context({.view_id = renderer.diagnostics_id(), .update_id = update_id});
        if (auto const revision = session.scene_revision(); scene_revision != revision) {
            renderer.set_interactive_world(session.world(), options);
            scene_revision = revision;
        }
        if (auto const revision = session.camera_revision(); camera_revision != revision) {
            renderer.camera_moved();
            camera_revision = revision;
        }

        auto const& camera = session.world().camera;
        renderer.prepare(camera, options);
        auto const preparation = renderer.poll_pipelines(camera, options);
        if (preparation.state == renderer::PipelinePreparation::State::Failed) {
            throw std::runtime_error(std::string(preparation.detail));
        }
        if (preparation.state == renderer::PipelinePreparation::State::Pending) {
            if (device.diagnostics_status().gpu_validation && preparation_step != preparation.detail) {
                preparation_step = preparation.detail;
                window.title(std::wstring(title) + L" - GPU validation - " +
                             std::wstring(preparation_step.begin(), preparation_step.end()));
            }
            platform::Window::wait_for_events(8);
            continue;
        }
        auto const dpi = window.dpi_scale();
        if (hud.visible()) {
            if (!compositor) {
                compositor.emplace(device, assets);
            }
            ui::Size const viewport{static_cast<float>(width) / dpi, static_cast<float>(height) / dpi};
            hud_draw.clear();
            hud_draw.image({.width = viewport.width, .height = viewport.height}, 1);
            hud.draw(hud_draw, viewport);
        }
        auto& commands = device.begin();
        try {
            renderer.record(camera, options);
            auto const preview = renderer.preview_texture();
            if (!preview.resource || preview.width != width || preview.height != height) {
                throw std::runtime_error("The rendered play frame does not match the presentation surface.");
            }
            static_assert(renderer::PreviewTexture::format == graphics::Device::color_format);
            static_assert((renderer::PreviewTexture::state & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0);
            if (hud.visible()) {
                static_assert((renderer::PreviewTexture::state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) != 0);
                ui::ImageBinding const image{1, preview.resource, renderer::PreviewTexture::format};
                auto const             destination = device.begin_back_buffer(*surface);
                compositor->record(commands, destination, width, height, dpi, hud_draw, std::span(&image, 1));
                device.end_back_buffer();
            } else {
                device.copy_to_back_buffer(*surface, *preview.resource);
            }
            device.submit(*surface, true, true);
        } catch (...) {
            if (device.is_recording()) {
                device.cancel_recording();
            }
            throw;
        }
        auto const heading = hud.visible() ? hud.heading() : std::wstring_view{};
        if (++frames == 1 || !preparation_step.empty() || heading != previous_heading || title_changed) {
            preparation_step = {};
            previous_heading = heading;
            title_changed = false;
            last_tick = steady_clock::now();
            auto caption = heading.empty() ? std::wstring(title)
                                           : std::wstring(owner ? L"TajsEngine - Play  |  " : L"TajsPlayer  |  ") + std::wstring(heading);
            if (!notice.empty()) {
                caption.append(L"  |  ").append(notice);
            } else if (audio.playing()) {
                caption.append(L"  |  F2  Stop sound");
            }
            window.title(caption);
        }
    }
    if (input_error) {
        std::rethrow_exception(input_error);
    }
    return frames;
}
} // namespace tajs::application
