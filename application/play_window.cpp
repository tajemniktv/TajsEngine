#include "application/play_window.h"

#include "application/play_audio.h"
#include "application/play_hud.h"
#include "application/play_view.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/platform/window.h"
#include "engine/platform/window_worker.h"
#include "engine/platform/message_timer.h"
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

    struct Frame {
        runtime::PlayPublication observation;
        std::uint64_t            publication_id = 0;
        diagnostics::Tick        published_at = 0;
        std::uint64_t            update = 0;
        unsigned                 width = 0, height = 0;
        float                    dpi = 1;
        ui::DrawList             hud;
        std::wstring             heading;
        std::wstring             notice;
        bool                     close = false, reset_capture = false;
    };
    struct Input {
        std::vector<core::InputEvent>        events;
        std::optional<std::filesystem::path> sound;
    } pending;
    bool             focused = true;
    platform::Window window(nullptr, owner, SIZE{960, 540});
    window.set_quit_on_destroy(false);
    auto const can_blend = owner && std::ranges::any_of(play.session().animation_playback(), [&](auto const& player) {
                               return player.clip_count > 1 && scene::entity_layer_active(play.session().level(), player.entity);
                           });
    auto const title = can_blend ? L"TajsEngine - Play  |  N  Next animation  |  F1  Controls"
                       : owner   ? L"TajsEngine - Play  |  F1  Controls"
                                 : L"TajsPlayer";
    window.title(std::wstring(title) + L" - Preparing scene");

    if (owner)
        window.set_file_drop_handler([&](POINT, std::vector<std::filesystem::path> paths) {
            pending.sound = paths.size() == 1 ? std::move(paths.front()) : std::filesystem::path{};
        });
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
                event.text = {}; // No text fields in Play. Never retain the platform view.
                if (event.type == PointerMove && !pending.events.empty() && pending.events.back().type == PointerMove) {
                    pending.events.back() = event;
                    return true;
                }
                if (event.type == FocusLost || event.type == FocusGained)
                    focused = event.type == FocusGained;
                if (pending.events.size() >= 512) {
                    pending.events.clear();
                    pending.events.push_back({.type = FocusLost});
                    if (focused)
                        pending.events.push_back({.type = FocusGained});
                    captured_buttons.reset();
                    window.set_ui_capture(false);
                    diagnostics::instant("Play input overflow reset", diagnostics::Category::Scene);
                }
                pending.events.push_back(event);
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

    auto& device = resources->device();
    auto  options = renderer::frame_options(play.session().settings());
    options.presentation_supported = false;
    auto const         surface = device.create_presentation_surface(window.handle());
    renderer::Renderer renderer(device, assets, resources, renderer::RendererLifetime::WaitForIdle, options.ray_geometry_mode,
                                options.ray_build);
    std::optional<ui::D3D12Compositor> compositor;

    auto const               renderer_id = renderer.diagnostics_id();
    PlayView                 view;
    runtime::PlayHud         hud(play);
    std::optional<PlayAudio> audio;
    std::wstring             notice;
    steady_clock::time_point notice_end{}, last_tick{};
    runtime::PlayVersion     published;
    std::uint64_t            publication_id = 0, source_update = 0;
    diagnostics::Tick        published_at = 0;
    std::shared_ptr<Frame>   result;
    // Only the simulation worker accesses the live session after startup.
    // The owner reads result after poll and moves it before the next dispatch.
    auto simulate = [&](Input input, unsigned width, unsigned height, float dpi, bool started) {
        TAJS_PROFILE_SCOPE_CATEGORY("Play update", diagnostics::Category::Scene);
        if (!audio)
            audio.emplace();
        auto       next = std::make_shared<Frame>();
        auto const now = steady_clock::now();
        if (now >= notice_end)
            notice.clear();
        if (input.sound) {
            try {
                if (input.sound->empty())
                    throw std::invalid_argument("Expected one sound");
                audio->start(play.session().world(), *input.sound);
                notice.clear();
            } catch (std::invalid_argument const&) {
                notice = L"Drop one mono PCM16 WAV up to 16 MiB";
            } catch (std::exception const&) {
                notice = L"Could not open sound or audio device";
            }
            notice_end = now + 5s;
        }
        for (auto const& event : input.events) {
            if (event.type == core::InputType::KeyDown && event.key == VK_F2 && audio->playing()) {
                audio->stop();
                notice.clear();
                continue;
            }
            if (hud.input(event))
                continue;
            play.session().input(event);
            if (event.type == core::InputType::KeyDown && event.key == VK_ESCAPE && !event.repeat)
                next->close = true;
        }
        try {
            auto const action = hud.apply_checkpoint();
            if (action != runtime::PlayHud::CheckpointAction::None) {
                notice = hud.checkpoint_feedback(action);
                notice_end = now + 2s;
                if (action == runtime::PlayHud::CheckpointAction::Restore) {
                    next->reset_capture = true;
                    last_tick = {};
                }
            }
        } catch (std::exception const&) {
            notice = hud.checkpoint_feedback(runtime::PlayHud::CheckpointAction::None);
            notice_end = now + 5s;
        }
        auto& session = play.session();
        if (started && last_tick != steady_clock::time_point{}) {
            auto       update = diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Scene, "Play.Simulation");
            auto const before = session.completed_fixed_ticks();
            auto const elapsed = duration_cast<nanoseconds>(now - last_tick);
            auto const admitted = std::min(elapsed, duration_cast<nanoseconds>(100ms));
            if (elapsed > admitted) {
                auto lost = diagnostics::make_event(diagnostics::EventKind::Instant, diagnostics::Category::Scene, "Play.TimeClamped",
                                                    "Exceeded the 100 ms live catch-up limit");
                lost.related_id = update.id;
                lost.value = duration<double, std::milli>(elapsed - admitted).count();
                diagnostics::set_unit(lost, "ms");
                static_cast<void>(diagnostics::record(lost));
            }
            session.advance(admitted);
            update.end = diagnostics::now();
            next->update = update.id;
            update.related_id = renderer_id;
            update.payload = {session.level().registry().epoch(), before, session.completed_fixed_ticks(), session.scene_revision()};
            update.value = static_cast<double>(session.completed_fixed_ticks() - before);
            diagnostics::set_unit(update, "fixed_ticks");
            static_cast<void>(diagnostics::record(update));
        }
        next->observation = session.publish();
        auto const version = next->observation.version;
        if (published != version) {
            if (version.epoch != published.epoch) {
                view.activate(version.epoch);
            }
            auto event = diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Scene, "Play.Published");
            event.related_id = next->update;
            source_update = next->update;
            event.payload = {version.epoch, version.sequence, version.tick, version.scene};
            published_at = event.begin;
            publication_id = event.id;
            static_cast<void>(diagnostics::record(event));
        }
        // Restoration and the old frame's submission belong to the old
        // lifetime. Start the new clock only after that boundary.
        if (started)
            last_tick = next->reset_capture ? steady_clock::now() : now;
        next->publication_id = publication_id;
        next->update = source_update;
        next->published_at = published_at;
        if (audio->playing() &&
            (published.epoch != version.epoch || published.motion != version.motion || published.scene != version.scene)) {
            try {
                audio->update(next->observation);
            } catch (std::exception const&) {
                audio->stop();
                notice = L"Audio output stopped";
                notice_end = now + 5s;
            }
        }
        published = version;
        next->width = width;
        next->height = height;
        next->dpi = dpi;
        if (hud.visible() && width && height) {
            ui::Size const viewport{static_cast<float>(width) / dpi, static_cast<float>(height) / dpi};
            next->hud.image({.width = viewport.width, .height = viewport.height}, 1);
            hud.draw(next->hud, viewport);
            next->heading = hud.heading();
        }
        next->notice = notice.empty() && audio->playing() ? L"F2  Stop sound" : notice;
        result = std::move(next);
    };

    // The renderer may skip publications. A checkpoint starts a fresh epoch
    // even when the restored Scene and camera revision numbers match.
    std::uint64_t    submitted_epoch = 0;
    std::string_view delay;
    std::wstring     preparation_step;
    bool             renderer_focused = false;
    auto             render = [&](Frame const& frame) {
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
            auto* commands = &device.begin();
            try {
                renderer.record_for_display(camera, options, [&] {
                    device.submit(false);
                    commands = &device.begin();
                });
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
                    compositor->record(*commands, destination, width, height, dpi, frame.hud, std::span(&image, 1));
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
        if (*skipped && delay.empty())
            delay = "Coalesced pending redraws";
        auto event = diagnostics::make_event(diagnostics::EventKind::Lifecycle, diagnostics::Category::Render, "Play.Submitted", delay);
        delay = {};
        event.related_id = frame.publication_id;
        event.frame_id = renderer.last_recorded_frame_id();
        event.payload = {version.epoch, version.sequence, version.tick, *skipped};
        event.value = diagnostics::milliseconds(frame.published_at, event.begin);
        diagnostics::set_unit(event, "ms");
        static_cast<void>(diagnostics::record(event));
    };

    platform::WindowWorker       simulation("Play simulation"), recording("Play render");
    platform::MessageTimer       timer;
    std::uint64_t                frames = 0;
    std::shared_ptr<Frame const> latest;
    std::wstring                 caption;
    steady_clock::time_point     next_tick{}, next_render{};
    window.show();
    try {
        while (window.poll(owner != nullptr) && !closed && window.handle()) {
            auto const now = steady_clock::now();
            diagnostics::instant("Play input poll", diagnostics::Category::Editor);
            auto const size = window.client_size();
            auto const width = static_cast<unsigned>(std::max(0L, size.cx)), height = static_cast<unsigned>(std::max(0L, size.cy));
            auto const dpi = window.dpi_scale();
            bool const ready = recording.poll();
            if (ready && submitted_epoch && std::exchange(submitted_epoch, 0) == view.epoch()) {
                ++frames;
                if (frames == frame_limit)
                    break;
            }
            if (simulation.poll()) {
                if (result) {
                    latest = std::move(result);
                    if (latest->close)
                        break;
                    if (latest->reset_capture) {
                        captured_buttons.reset();
                        window.set_ui_capture(false);
                    }
                }
                if (now >= next_tick || !pending.events.empty() || pending.sound) {
                    simulation.submit([&, input = std::exchange(pending, {}), width, height, dpi, started = frames != 0]() mutable {
                        simulate(std::move(input), width, height, dpi, started);
                    });
                    next_tick = now + 8ms;
                }
            }
            std::shared_ptr<Frame const> render_frame;
            if (ready && latest) {
                auto heading = latest->heading.empty()
                                   ? std::wstring(title)
                                   : std::wstring(owner ? L"TajsEngine - Play  |  " : L"TajsPlayer  |  ") + latest->heading;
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
        if (submitted_epoch && submitted_epoch == view.epoch())
            ++frames;
        simulation.drain();
        simulation.poll();
    } catch (...) {
        simulation.drain();
        try {
            simulation.poll();
        } catch (...) {
        }
        simulation.submit([&] { audio.reset(); });
        throw;
    }
    simulation.submit([&] { audio.reset(); });
    return frames;
}
} // namespace tajs::application
