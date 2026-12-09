#include "editor/editor_windows.h"

#include "editor/asset_thumbnails.h"
#include "editor/editor_shortcuts.h"
#include "engine/core/log.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/ui/d3d12_compositor.h"

#include <algorithm>
#include <cmath>

namespace tajs::editor {
EditorWindow::EditorWindow(graphics::Device& device, WindowRole window_role, HostId id, HWND owner)
    : role(window_role), host(id), window(nullptr, owner), workspace(window), automation(window.handle()),
      surface(device.create_presentation_surface(window.handle())) {
    constexpr auto modifier = static_cast<BYTE>(FVIRTKEY | FCONTROL);
    std::array     shortcuts{ACCEL{modifier, 'S', static_cast<WORD>(Action::Save)}, ACCEL{modifier, 'Z', static_cast<WORD>(Action::Undo)},
                             ACCEL{modifier, 'Y', static_cast<WORD>(Action::Redo)}};
    window.set_shortcuts(shortcuts);
    window.set_handler([this](UINT message, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
        if (message == WM_GETOBJECT) {
            return automation.object(wparam, lparam, workspace.semantic_tree());
        }
        if (message == ui::UiAutomation::action_message) {
            automation.perform_pending(workspace.semantic_tree());
            return 0;
        }
        if (message == WM_CLOSE) {
            switch (role) {
                case WindowRole::Main:
                    workspace.command({.action = Action::Close});
                    break;
                case WindowRole::Document:
                    workspace.close_active_document();
                    break;
                case WindowRole::Panel:
                    workspace.close_panel();
                    break;
            }
            return 0;
        }
        if (message == WM_COMMAND && HIWORD(wparam) == 1) {
            auto const  action = static_cast<Action>(LOWORD(wparam));
            auto const* focused = workspace.semantic_tree().focused();
            if (focused && focused->role == ui::Role::TextField && (action == Action::Undo || action == Action::Redo)) {
                workspace.input({.type = ui::InputType::KeyDown,
                                 .key = static_cast<std::uint32_t>(action == Action::Undo ? L'Z' : L'Y'),
                                 .control = true});
            } else {
                workspace.command({.action = action});
            }
            return 0;
        }
        return std::nullopt;
    });
    window.set_ui_input(
        [this](ui::InputEvent const& event) {
            bool const handled = workspace.input(event);
            window.set_ui_capture(workspace.input_captured());
            return handled;
        },
        [this](POINT point) { return workspace.viewport_interactive(dip_point(point)); }, [this] { return workspace.text_caret(); });
    if (role == WindowRole::Main) {
        auto bindings = editor_accelerators();
        window.set_shortcuts(bindings);
        window.use_client_caption([this](POINT point) { return workspace.caption_interactive(dip_point(point)); },
                                  [this](POINT point) { return workspace.caption_maximize(dip_point(point)); });
    } else {
        window.set_move_completed([this](core::Point screen) { workspace.finish_window_drag(screen); });
    }
}

ui::Point EditorWindow::dip_point(POINT point) const {
    auto const dpi = window.dpi_scale();
    return {.x = static_cast<float>(point.x) / dpi, .y = static_cast<float>(point.y) / dpi};
}

void EditorWindow::set_file_import_handler(std::function<void(std::vector<std::filesystem::path>)> handler) {
    window.set_file_drop_handler([this, handler = std::move(handler)](POINT point, std::vector<std::filesystem::path> paths) {
        if (workspace.content_interactive(dip_point(point))) {
            handler(std::move(paths));
        }
    });
}

WindowExtent EditorWindow::measure() {
    auto const client = window.client_size();
    auto const dpi = window.dpi_scale();
    workspace.resize(static_cast<float>(client.cx) / dpi, static_cast<float>(client.cy) / dpi);
    auto const bounds = workspace.viewport_rect();
    window.set_scene_region({.left = std::lround(bounds.x * dpi),
                             .top = std::lround(bounds.y * dpi),
                             .right = std::lround(bounds.right() * dpi),
                             .bottom = std::lround(bounds.bottom() * dpi)});
    return {client, window.viewport_size(), dpi};
}

void EditorWindow::update_dirty() {
    bool const redraw = window.take_redraw();
    dirty = workspace.consume_present_dirty() || redraw || dirty;
    if (dirty && automation.requested()) {
        automation.publish(workspace.semantic_tree());
    }
}

void EditorWindow::set_frame_limit(unsigned limit) {
    if (frame_limit_ != limit) {
        frame_limit_ = limit;
        next_frame = {};
    }
}

void EditorWindow::present(graphics::Device& device, ui::D3D12Compositor& compositor, AssetThumbnails& thumbnails,
                           ID3D12GraphicsCommandList& commands, WindowExtent const& extent, std::vector<ui::ImageBinding>& images,
                           bool vsync, bool rendered_scene, Clock::time_point start, FrameGenerationPresentation const* generation) {
    TAJS_PROFILE_SCOPE_CATEGORY("Host composition and presentation", diagnostics::Category::Editor);
    auto make_summary = [&](diagnostics::FrameKind kind) {
        diagnostics::FrameSummary frame;
        frame.id = diagnostics::next_id();
        frame.kind = kind;
        frame.host_id = host;
        frame.view_id = diagnostic_context.view_id;
        frame.update_id = diagnostic_context.update_id;
        frame.project_generation = diagnostic_context.project_generation;
        frame.settings_revision = diagnostic_context.settings_revision;
        frame.camera_revision = diagnostic_context.camera_revision;
        frame.renderer_id = scene_renderer_id;
        frame.source_frame_id = frame.scene_image_id = scene_image_id;
        frame.reused_image = scene_image_id != 0 && scene_image_id == last_presented_image_id;
        frame.width = static_cast<unsigned>(extent.client.cx);
        frame.height = static_cast<unsigned>(extent.client.cy);
        frame.begin = diagnostics::now();
        return frame;
    };
    auto composition = make_summary(diagnostics::FrameKind::Composition);
    workspace.set_presentation_rate(present_seconds > 0.0 ? 1.0 / present_seconds : 0.0);
    auto const& draw = workspace.draw_list();
    auto        thumbnail_context = diagnostic_context;
    thumbnail_context.view_id = 0;
    thumbnails.set_diagnostic_context(thumbnail_context);
    thumbnails.append(device, commands, draw, workspace, images);
    bool generate = false;
    if (rendered_scene && generation && generation->scene) {
        auto const image = std::ranges::find_if(draw.commands(), [](ui::DrawCommand const& command) {
            return command.type == ui::DrawType::Image && command.texture == Workspace::viewport_texture;
        });
        if (image != draw.commands().end() && image->uv.x == 0.F && image->uv.y == 0.F && image->uv.width == 1.F &&
            image->uv.height == 1.F) {
            auto const bounds = ui::intersect(image->bounds, image->clip);
            RECT const viewport{.left = std::lround(bounds.x * extent.dpi),
                                .top = std::lround(bounds.y * extent.dpi),
                                .right = std::lround(bounds.right() * extent.dpi),
                                .bottom = std::lround(bounds.bottom() * extent.dpi)};
            generate = surface->prepare_frame_generation(commands, generation->input, viewport);
        }
    }
    if (!generate) {
        surface->disable_frame_generation();
        auto const diagnostic = generation ? surface->frame_generation_status().message : std::string{};
        if (!diagnostic.empty() && diagnostic != frame_generation_diagnostic_) {
            core::log(core::LogLevel::Warning, "fsr", diagnostic);
        }
        frame_generation_diagnostic_ = diagnostic;
    } else {
        frame_generation_diagnostic_.clear();
    }
    auto const destination = device.begin_back_buffer(*surface);
    auto const width = static_cast<unsigned>(extent.client.cx), height = static_cast<unsigned>(extent.client.cy);
    if (generate) {
        auto scene_images = images;
        auto scene = std::ranges::find(scene_images, Workspace::viewport_texture, &ui::ImageBinding::id);
        if (scene == scene_images.end()) {
            scene_images.push_back(
                {.id = Workspace::viewport_texture, .resource = generation->scene, .format = graphics::Device::color_format});
        } else {
            scene->resource = generation->scene;
            scene->format = graphics::Device::color_format;
            scene->premultiplied = false;
        }
        compositor.record(commands, destination, width, height, extent.dpi, draw, scene_images,
                          {.layer = ui::CompositionLayer::Scene,
                           .scene_texture = Workspace::viewport_texture,
                           .diagnostic_id = composition.id,
                           .host_id = host});
        auto const ui_target = surface->begin_frame_generation_ui(commands);
        auto       overlay_images = images;
        auto       overlay = std::ranges::find(overlay_images, Workspace::viewport_texture, &ui::ImageBinding::id);
        if (overlay == overlay_images.end()) {
            overlay_images.push_back({.id = Workspace::viewport_texture,
                                      .resource = generation->overlay,
                                      .format = graphics::Device::color_format,
                                      .premultiplied = true});
        } else {
            overlay->resource = generation->overlay;
            overlay->format = graphics::Device::color_format;
            overlay->premultiplied = true;
        }
        compositor.record(commands, ui_target, width, height, extent.dpi, draw, overlay_images,
                          {.layer = ui::CompositionLayer::Overlay,
                           .scene_texture = Workspace::viewport_texture,
                           .diagnostic_id = composition.id,
                           .host_id = host});
        if (!surface->end_frame_generation_ui(commands)) {
            surface->disable_frame_generation();
            compositor.record(commands, destination, width, height, extent.dpi, draw, images,
                              {.diagnostic_id = composition.id, .host_id = host});
        }
    } else {
        compositor.record(commands, destination, width, height, extent.dpi, draw, images,
                          {.diagnostic_id = composition.id, .host_id = host});
    }
    device.end_back_buffer();
    composition.end = diagnostics::now();
    composition.cpu_elapsed_ms = diagnostics::milliseconds(composition.begin, composition.end);
    auto       present = make_summary(diagnostics::FrameKind::Present);
    auto const expected_recording = device.recording_snapshot().recording_id;
    auto const previous_present = surface->last_present_record().id;
    auto const generated_before = surface->frame_generation_status().generated_frames;
    auto       finish_present = [&](bool succeeded) {
        auto const batch = device.last_submission_snapshot();
        bool const submitted = batch.recording_id == expected_recording && batch.executed();
        composition.recording_id = present.recording_id = expected_recording;
        composition.submission_id = present.submission_id = submitted ? batch.submission_id : 0;
        composition.fence_value = present.fence_value = submitted ? batch.fence_value : 0;
        composition.status = submitted ? diagnostics::Status::Valid : diagnostics::Status::Canceled;
        auto const& call = surface->last_present_record();
        bool const  started = call.id != previous_present && call.recording_id == expected_recording;
        bool const  completed = started && call.end != 0 && call.end >= call.begin;
        if (started) {
            present.id = call.id;
            present.begin = call.begin;
            std::string_view const label =
                call.proxy ? (call.vsync ? "FSRProxy.vsync" : "FSRProxy.immediate") : (call.vsync ? "DXGI.vsync" : "DXGI.immediate");
            std::ranges::copy(label, present.label.begin());
        }
        if (completed) {
            present.end = call.end;
            present.cpu_elapsed_ms = diagnostics::milliseconds(call.begin, call.end);
            present.status = SUCCEEDED(static_cast<HRESULT>(call.result)) ? diagnostics::Status::Valid : diagnostics::Status::Error;
        } else {
            present.end = present.begin;
            present.cpu_elapsed_ms = 0;
            present.status = started ? diagnostics::Status::Error : diagnostics::Status::NotRecorded;
        }
        if (!succeeded && submitted) {
            auto failure = diagnostics::make_event(diagnostics::EventKind::Diagnostic, diagnostics::Category::Submit,
                                                   "Host submit or presentation failed after execution");
            failure.related_id = batch.submission_id;
            failure.status = diagnostics::Status::Error;
            static_cast<void>(diagnostics::record(failure));
        }
        auto const generated_after = surface->frame_generation_status().generated_frames;
        bool const generated_outputs = generated_after > generated_before;
        static_cast<void>(diagnostics::record(composition));
        static_cast<void>(diagnostics::record(present));
        if (generated_outputs) {
            auto event = diagnostics::make_event(diagnostics::EventKind::Presentation, diagnostics::Category::Present,
                                                 "Frame generation outputs", "Generated outputs are not observed display events");
            event.related_id = present.id;
            event.frame_id = scene_image_id;
            event.payload = {host, diagnostic_context.view_id, present.submission_id, generated_after - generated_before};
            event.value = static_cast<double>(generated_after - generated_before);
            static_cast<void>(diagnostics::record(event));
        }
    };
    try {
        TAJS_PROFILE_SCOPE_CATEGORY("Submit and Present CPU", diagnostics::Category::Present);
        device.submit(*surface, vsync, false);
    } catch (...) {
        finish_present(false);
        throw;
    }
    finish_present(true);
    submission = device.last_submission();
    last_presented_image_id = scene_image_id;
    auto const now = Clock::now();
    if (last_present != Clock::time_point{}) {
        auto const seconds = std::chrono::duration<double>(now - last_present).count();
        present_seconds = present_seconds > 0.0 ? std::lerp(present_seconds, seconds, 0.15) : seconds;
        diagnostics::counter("Host CPU present-return interval", seconds * 1000.0, "ms", diagnostics::Category::Present, host);
    }
    last_present = now;
    if (frame_limit_ != 0U) {
        auto const period = std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1.0 / static_cast<double>(frame_limit_)));
        next_frame = start + period;
    }
    viewport_waits_for_ui = !rendered_scene && extent.viewport.cx > 0 && extent.viewport.cy > 0;
    ready_event = nullptr;
    workspace.consume_present_dirty();
    dirty = false;
}

EditorWindows::EditorWindows(graphics::Device& device) : device_(device), main_(device, WindowRole::Main, main_document_host) {}

EditorWindow* EditorWindows::secondary(HostId host) const {
    auto const found = std::ranges::find_if(secondary_, [host](auto const& window) { return window->host == host && !window->closing; });
    return found == secondary_.end() ? nullptr : found->get();
}

std::unique_ptr<EditorWindow> EditorWindows::create(WindowRole role) {
    return std::make_unique<EditorWindow>(device_, role, next_host_++, main_.window.handle());
}

EditorWindow& EditorWindows::adopt(std::unique_ptr<EditorWindow> window) {
    secondary_.push_back(std::move(window));
    return *secondary_.back();
}

void EditorWindows::preview_window_drag(EditorWindow const& source, std::optional<core::Point> screen) {
    if (screen) {
        if (auto const bounds = main_.workspace.window_dock_preview(*screen, source.panel)) {
            drag_preview_.show(main_.window.handle(), *bounds, L"Dock " + source.workspace.drag_title(), true);
            return;
        }
    }
    drag_preview_.hide();
}

void EditorWindows::preview_floating_tab(std::optional<core::Point> screen, std::wstring_view title) {
    if (!screen) {
        drag_preview_.hide();
        return;
    }
    auto const dpi = main_.window.dpi_scale();
    drag_preview_.show(main_.window.handle(), {screen->x - 90.F * dpi, screen->y - 58.F * dpi, 226.F * dpi, 40.F * dpi},
                       std::wstring(title) + L" · Float as a window", false);
}

void EditorWindows::clear_asset_drag() {
    if (auto const host = std::exchange(asset_drag_host_, std::nullopt)) {
        auto* const previous = *host == main_document_host ? &main_ : secondary(*host);
        if (previous) {
            previous->workspace.asset_drop({}, {}, AssetDragPhase::Cancel);
        }
    }
}

bool EditorWindows::route_asset_drag(EditorWindow& source, assets::AssetId asset, ui::Point point, AssetDragPhase phase) {
    bool const native_drag = GetCapture() == source.window.handle();
    if (phase == AssetDragPhase::Cancel) {
        clear_asset_drag();
        if (native_drag) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
        return false;
    }

    // Native capture sends client coordinates to the source even when the
    // pointer is over a different window. Semantic drags stay in their host.
    EditorWindow* destination = &source;
    if (native_drag) {
        auto const dpi = source.window.dpi_scale();
        POINT      screen{std::lround(point.x * dpi), std::lround(point.y * dpi)};
        if (!ClientToScreen(source.window.handle(), &screen)) {
            return true;
        }
        auto const window = GetAncestor(WindowFromPoint(screen), GA_ROOT);
        destination = window == main_.window.handle() ? &main_ : nullptr;
        if (!destination) {
            auto const found =
                std::ranges::find_if(secondary_, [window](auto const& host) { return !host->closing && host->window.handle() == window; });
            if (found != secondary_.end()) {
                destination = found->get();
            }
        }
        if (destination && ScreenToClient(destination->window.handle(), &screen)) {
            point = destination->dip_point(screen);
        } else {
            destination = nullptr;
        }
    }

    if (!destination || asset_drag_host_ != destination->host) {
        clear_asset_drag();
    }
    auto result = AssetDropResult::None;
    if (destination) {
        if (destination != &source) {
            static_cast<void>(destination->workspace.semantic_tree());
        }
        result = destination->workspace.asset_drop(asset, point, phase);
        if (phase == AssetDragPhase::Hover) {
            asset_drag_host_ = destination->host;
        } else {
            asset_drag_host_.reset();
        }
    }
    if (native_drag && phase == AssetDragPhase::Hover) {
        SetCursor(LoadCursorW(nullptr, result == AssetDropResult::Accepted                             ? IDC_HAND
                                       : result == AssetDropResult::Rejected || destination != &source ? IDC_NO
                                                                                                       : IDC_ARROW));
    }
    return destination != &source || result != AssetDropResult::None;
}

void EditorWindows::retire(EditorWindow& window) {
    drag_preview_.hide();
    if (asset_drag_host_ == window.host) {
        clear_asset_drag();
    }
    window.closing = true;
    window.workspace.set_command_sink({});
    window.window.hide();
}

void EditorWindows::collect() {
    static_cast<void>(
        std::erase_if(secondary_, [&](auto const& window) { return window->closing && device_.submission_complete(window->submission); }));
}
} // namespace tajs::editor
