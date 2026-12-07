#include "editor/editor.h"

#include "editor/tool_window.h"
#include "editor/asset_thumbnails.h"
#include "editor/editor_commands.h"
#include "editor/editor_shortcuts.h"
#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "editor/transform_gizmo.h"
#include "editor/ui_script.h"
#include "editor/workspace.h"
#include "engine/assets/gltf.h"
#include "engine/assets/native_import.h"
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/png.h"
#include "engine/platform/system_utilization.h"
#include "engine/platform/ui_automation.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/authoring.h"
#include "engine/scene/authoring_history.h"
#include "engine/scene/components.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/native_project.h"
#include "engine/scene/project_authoring.h"
#include "engine/scene/units.h"
#include "engine/ui/d3d12_compositor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <future>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace tajs::editor {
namespace {
using namespace renderer;
using namespace DirectX;
using platform::PointerPhase;
using scene::Bounds;
using scene::Camera;
using scene::LevelDocument;
using scene::SceneObject;

using Selection = scene::AuthoringSelection;
using Edit = scene::AuthoringSnapshot;

struct PlaneDrag {
    XMFLOAT3 start;
    XMFLOAT3 normal;
    XMFLOAT3 x;
    XMFLOAT3 z;
};

struct UniformScaleDrag {
    float start_y;
};

using DragConstraint = std::variant<PlaneDrag, AxisDrag, RotationDrag, UniformScaleDrag>;

struct Move {
    Edit            before;
    scene::EntityId entity;
    DragConstraint  constraint;
    TransformTool   tool;
    XMFLOAT3        object_start;
    XMFLOAT4X4      world_start;
    float           span_m;
    XMFLOAT3        last_delta{};
    bool            changed = false;

    [[nodiscard]] std::optional<unsigned> active_axis() const {
        if (auto const* axis = std::get_if<AxisDrag>(&constraint)) {
            return axis->axis;
        }
        if (auto const* rotation = std::get_if<RotationDrag>(&constraint)) {
            return rotation->axis;
        }
        return std::nullopt;
    }
};

bool distinct_drag_delta(XMFLOAT3 a, XMFLOAT3 b) { return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z) > 0.0001F; }

struct PendingNativeImport {
    std::filesystem::path                   source;
    assets::NativeImportOptions             options;
    std::uint64_t                           project_session;
    std::future<assets::NativeImportSource> result;
};

struct ReimportConfirmation {
    assets::AssetDatabase      edited;
    assets::NativeImportResult result;
    std::filesystem::path      source;
};

class Editor {
public:
    Editor(std::filesystem::path const& assets, std::filesystem::path const& scene, bool const warp, bool const validation,
           bool const ambient_occlusion)
        : window_(nullptr), workspace_(window_), automation_(window_.handle()), graphics_(window_.handle(), warp, validation),
          utilization_(warp ? std::nullopt : std::optional{graphics_.native().GetAdapterLuid()}), renderer_(graphics_, assets),
          compositor_(graphics_, assets), thumbnails_(assets), no_ao_override_(!ambient_occlusion) {
        workspace_.set_asset_preview_lookup([this](assets::AssetId asset) { return thumbnails_.status(asset); });
        window_.set_handler([this](UINT message, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
            if (message == WM_GETOBJECT) {
                if (auto const result = automation_.object(wparam, lparam, workspace_.semantic_tree())) {
                    return result;
                }
            }
            if (message == platform::UiAutomation::action_message) {
                automation_.perform_pending(workspace_.semantic_tree());
                return 0;
            }
            if (message == WM_CLOSE) {
                window_events_.push_back({.action = Action::Close});
                return 0;
            }
            if (message == WM_COMMAND && HIWORD(wparam) == 1) {
                auto const  action = static_cast<Action>(LOWORD(wparam));
                auto const* focus = workspace_.semantic_tree().focused();
                if (focus && focus->role == ui::Role::TextField && (action == Action::Undo || action == Action::Redo)) {
                    ui::InputEvent edit_key{.type = ui::InputType::KeyDown, .position = {}};
                    edit_key.key = static_cast<std::uint32_t>(action == Action::Undo ? L'Z' : L'Y');
                    edit_key.control = true;
                    workspace_.input(edit_key);
                } else {
                    window_events_.push_back({.action = action});
                }
                return 0;
            }
            return std::nullopt;
        });
        auto shortcuts = editor_accelerators();
        window_.set_shortcuts(shortcuts);
        window_.set_ui_input(
            [this](ui::InputEvent const& event) {
                bool const handled = workspace_.input(event);
                window_.set_ui_capture(workspace_.input_captured());
                return handled;
            },
            [this](POINT point) { return workspace_.viewport_interactive(dip_point(point)); }, [this] { return workspace_.text_caret(); });
        window_.use_client_caption(
            [this](POINT point) {
                auto const position = dip_point(point);
                return workspace_.caption_interactive(position);
            },
            [this](POINT point) { return workspace_.caption_maximize(dip_point(point)); });
        window_.set_file_drop_handler([this](POINT point, std::vector<std::filesystem::path> paths) {
            if (workspace_.content_interactive(dip_point(point))) {
                for (auto& path : paths) {
                    content_imports_.push_back(std::move(path));
                }
            }
        });
        std::wstring preference_issue;
        try {
            preferences_path_ = editor_preferences_path();
            preferences_ = load_or_migrate_editor_preferences();
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not read editor preferences: {}", error.what());
            preference_issue = L"Using default editor settings. " + wide(error.what());
        }
        workspace_.restore_layout(preferences_.workspace);
        graphics_.set_vsync(preferences_.vsync);
        if (scene.empty() || scene::is_gltf(scene)) {
            auto database = std::make_shared<assets::AssetDatabase const>();
            establish(tajs::scene::create_default_level(), L"Untitled", {}, {}, database);
            saved_database_ = std::move(database);
        }
        if (!scene.empty()) {
            open(scene);
        }
        if (!preference_issue.empty()) {
            workspace_.set_status(std::move(preference_issue));
        }
    }

    ~Editor() {
        if (!tool_windows_.empty()) {
            try {
                graphics_.wait_idle();
            } catch (std::exception const&) {
                // Device removal can leave the graphics queue unavailable during shutdown.
            }
        }
    }

    void run(std::filesystem::path const& script_path) {
        std::optional<UiScript> script;
        if (!script_path.empty()) {
            script.emplace(script_path);
            compositor_.enable_profiling();
        }
        UiScriptState script_state;
        activate_tool_windows_ = !script;
        window_.show(!script);
        FrameTiming       timing;
        auto              previous_tick = Clock::now();
        Clock::time_point next_load_update{};
        while (!closed_ && window_.poll()) {
            auto const tick = Clock::now();
            workspace_.poll();
            if (thumbnails_.prepare(graphics_, renderer_)) {
                workspace_.refresh_asset_previews();
                for (auto& tool : tool_windows_) {
                    tool->workspace.refresh_asset_previews();
                }
                present_dirty_ = true;
            }
            if (tick >= next_load_update) {
                workspace_.set_system_load(utilization_.latest());
                next_load_update = tick + std::chrono::seconds(1);
            }
            float const elapsed = std::min(0.05F, std::chrono::duration<float>(tick - previous_tick).count());
            previous_tick = tick;
            process_editor_actions();
            if (closed_ || (script && script->done())) {
                break;
            }
            record_tool_frames();
            auto const                input = update_frame_input(elapsed);
            std::chrono::milliseconds script_delay{};
            if (script && step_script(*script, script_state, tick, script_delay)) {
                // Apply scripted actions through the normal editor event loop before advancing.
                continue;
            }
            auto work = plan_scene_work(input);
            if (auto* commands = try_begin_editor_frame(input, work, timing, tick, script_delay)) {
                record_editor_frame(*commands, input, work, timing, script_state);
            }
        }
        graphics_.wait_idle();
    }

private:
    using Clock = platform::MessageTimer::Clock;

    struct FrameTiming {
        platform::MessageTimer timer;
        Clock::time_point      last_present{};
        Clock::time_point      next_frame{};
        Clock::time_point      frame_start{};
        HANDLE                 ready_frame_event = nullptr;
        unsigned               frame_limit = 0;
        double                 present_seconds = 0.0;
    };

    struct FrameInput {
        SIZE  client{};
        SIZE  viewport{};
        float dpi = 1.0F;
        bool  moving_camera = false;
    };

    struct SceneWork {
        bool preview_ready = false;
        bool changed = false;
        bool render = false;
        bool refresh_overlay = false;
        bool waiting_for_submission = false;
    };

    void process_editor_actions() {
        for (auto callbacks = std::exchange(ui_callbacks_, {}); auto& callback : callbacks) {
            try {
                callback();
            } catch (std::exception const& error) {
                core::log_format(core::LogLevel::Warning, "editor", "Editor dialog action failed: {}", error.what());
                workspace_.set_status(wide(error.what()));
            }
        }
        auto const take_events = [&] {
            auto events = std::exchange(window_events_, {});
            auto widgets = workspace_.take_events();
            std::ranges::move(widgets, std::back_inserter(events));
            for (auto& tool : tool_windows_) {
                auto tool_events = tool->workspace.take_events();
                std::ranges::move(tool_events, std::back_inserter(events));
                std::ranges::move(std::exchange(tool->shortcut_events, {}), std::back_inserter(events));
            }
            return events;
        };
        for (auto events = take_events(); !events.empty() && !closed_; events = take_events()) {
            for (auto const& event : events) {
                try {
                    dispatch(event);
                    if (closed_) {
                        break;
                    }
                } catch (std::exception const& error) {
                    core::log_format(core::LogLevel::Warning, "editor", "Editor action {} failed: {}", static_cast<unsigned>(event.action),
                                     error.what());
                    workspace_.set_status(wide(error.what()));
                }
            }
        }
        if (!closed_) {
            auto const apply = [&](Workspace& view) {
                for (auto const& event : view.take_asset_events()) {
                    try {
                        dispatch_native_asset(event);
                    } catch (std::exception const& error) {
                        core::log_format(core::LogLevel::Warning, "assets", "Asset operation failed: {}", error.what());
                        set_asset_catalog();
                        view.set_status(wide(error.what()));
                    }
                }
            };
            apply(workspace_);
            for (auto& tool : tool_windows_) {
                apply(tool->workspace);
            }
        }
    }

    void report_dialog_enqueue_failure(std::string_view detail, bool releases_transition) noexcept {
        if (releases_transition) {
            transition_prompt_ = false;
        }
        core::log_format(core::LogLevel::Warning, "editor", "Could not queue editor dialog action: {}", detail);
        try {
            workspace_.set_status(L"Could not queue the editor dialog action.");
        } catch (...) {
            // Diagnostics must not escape the window callback.
        }
    }

    template <class MakeAction> void enqueue_dialog_action(MakeAction&& make_action, bool releases_transition = false) noexcept {
        try {
            ui_callbacks_.emplace_back(std::forward<MakeAction>(make_action)());
        } catch (std::exception const& error) {
            report_dialog_enqueue_failure(error.what(), releases_transition);
        } catch (...) {
            report_dialog_enqueue_failure("unknown error", releases_transition);
        }
    }

    FrameInput update_frame_input(float elapsed) {
        finish_native_import();
        while (!import_pending() && !transition_prompt_ && !content_imports_.empty()) {
            auto source = std::move(content_imports_.front());
            content_imports_.pop_front();
            try {
                auto const extension = source.extension().wstring();
                auto const ext = [&](wchar_t const* value) {
                    return CompareStringOrdinal(extension.c_str(), -1, value, -1, TRUE) == CSTR_EQUAL;
                };
                if (scene::is_gltf(source)) {
                    begin_native_import(source, assets::AssetKind::StaticMesh);
                } else if (ext(L".hdr")) {
                    begin_native_import(source, assets::AssetKind::EnvironmentTexture);
                } else if (ext(L".png") || ext(L".jpg") || ext(L".jpeg") || ext(L".tif") || ext(L".tiff") || ext(L".bmp")) {
                    begin_native_import(source, assets::AssetKind::Texture2D);
                } else {
                    workspace_.set_status(L"No native importer for " + source.filename().wstring());
                }
            } catch (std::exception const& error) {
                workspace_.set_status(wide(error.what()));
            }
        }
        handle_keys();
        auto const  client = window_.client_size();
        float const dpi = window_.dpi_scale();
        workspace_.resize(static_cast<float>(client.cx) / dpi, static_cast<float>(client.cy) / dpi);
        auto const viewport_bounds = workspace_.viewport_rect();
        window_.set_scene_region({.left = std::lround(viewport_bounds.x * dpi),
                                  .top = std::lround(viewport_bounds.y * dpi),
                                  .right = std::lround(viewport_bounds.right() * dpi),
                                  .bottom = std::lround(viewport_bounds.bottom() * dpi)});
        SIZE const size = window_.viewport_size();
        for (auto const& event : window_.take_pointer_events()) {
            handle_pointer(event, size);
        }
        bool const moving_camera = update_camera(elapsed);
        bool const window_dirty = window_.take_redraw();
        present_dirty_ = workspace_.consume_present_dirty() || window_dirty || present_dirty_;
        if (present_dirty_ && automation_.requested()) {
            automation_.publish(workspace_.semantic_tree());
        }
        return {.client = client, .viewport = size, .dpi = dpi, .moving_camera = moving_camera};
    }

    bool step_script(UiScript& script, UiScriptState& state, Clock::time_point tick, std::chrono::milliseconds& delay) {
        state.path_samples = renderer_.path_samples();
        state.workspace = workspace_.profile();
        state.text = ui::text_layout_stats();
        state.composition = compositor_.stats();
        if (script.step(workspace_.semantic_tree(), state, tick)) {
            return true;
        }

        delay = script.delay_remaining(tick);
        if (delay.count() == 0 && script.waiting_for_frame(state.presented)) {
            present_dirty_ = true;
        }
        return false;
    }

    SceneWork plan_scene_work(FrameInput const& input) {
        auto const size = input.viewport;
        if (input.moving_camera || size.cx != scene_extent_.cx || size.cy != scene_extent_.cy) {
            scene_dirty_ = scene_dirty_ | ui::Dirty::View;
        }

        bool const visible = size.cx > 0 && size.cy > 0;
        bool const preview_ready = renderer_.preview_texture().resource != nullptr;
        bool const changed = scene_dirty_ != ui::Dirty::None;
        bool const can_record = graphics_.submission_complete(scene_submission_);
        bool const urgent = (changed && input.moving_camera) || scene_waits_for_ui_;
        return {.preview_ready = preview_ready,
                .render = visible && can_record && (!preview_ready || urgent || !present_dirty_),
                .refresh_overlay = visible && overlay_dirty_ && preview_ready && !changed,
                .waiting_for_submission = visible && !can_record};
    }

    ID3D12GraphicsCommandList* try_begin_editor_frame(FrameInput const& input, SceneWork& work, FrameTiming& timing, Clock::time_point tick,
                                                      std::chrono::milliseconds script_delay) {
        using namespace std::chrono_literals;
        bool const background_work = import_pending() || thumbnails_.pending() || std::ranges::any_of(tool_windows_, [](auto const& tool) {
                                         return tool->closing || (tool->dirty && IsIconic(tool->window.handle()) == FALSE);
                                     });
        if (input.client.cx <= 0 || input.client.cy <= 0 || (!present_dirty_ && !work.render && !work.refresh_overlay)) {
            if (!work.waiting_for_submission) {
                timing.next_frame = {};
                timing.last_present = {};
                timing.present_seconds = 0.0;
            }
            auto const idle_delay = work.waiting_for_submission ? 4ms : background_work ? 32ms : 1000ms;
            auto const delay = script_delay > 0ms ? std::min(idle_delay, script_delay) : idle_delay;
            platform::Window::wait_for_events(static_cast<DWORD>(delay.count()));
            return nullptr;
        }
        if (!graphics_.try_resize_swap_chain(static_cast<unsigned>(input.client.cx), static_cast<unsigned>(input.client.cy))) {
            platform::Window::wait_for_events(8UL);
            return nullptr;
        }
        if (timing.frame_limit != preferences_.frame_limit) {
            timing.frame_limit = preferences_.frame_limit;
            timing.next_frame = {};
        }
        timing.frame_start = Clock::now();
        if (work.render && work.preview_ready && timing.frame_start < timing.next_frame) {
            if (!present_dirty_ && !work.refresh_overlay) {
                auto deadline =
                    input.moving_camera || background_work ? std::min(timing.next_frame, timing.frame_start + 16ms) : timing.next_frame;
                if (script_delay > 0ms) {
                    deadline = std::min(deadline, tick + script_delay);
                }
                timing.timer.wait_until(deadline);
                return nullptr;
            }
            // Keep workspace composition responsive while the viewport is paced.
            work.render = false;
        }
        if (auto* const event = graphics_.frame_ready_event(); event && event != timing.ready_frame_event) {
            auto const result = platform::wait_for_messages_or_event(event, input.moving_camera || background_work ? 16U : INFINITE);
            if (result != WAIT_FAILED) {
                if (result == WAIT_OBJECT_0) {
                    timing.ready_frame_event = event;
                }
                // Poll and apply input again when the presentation queue makes room.
                return nullptr;
            }
        }
        if (work.render) {
            renderer_.resize(static_cast<unsigned>(input.viewport.cx), static_cast<unsigned>(input.viewport.cy));
        }
        auto* commands = graphics_.try_begin_frame();
        if (!commands) {
            platform::Window::wait_for_events(4UL);
        }
        return commands;
    }

    void update_render_timing(FrameTiming& timing) {
        auto const now = timing.frame_start;
        if (timing.frame_limit != 0U) {
            auto const period =
                std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1.0 / static_cast<double>(timing.frame_limit)));
            // Keep the cadence through small wake-up delays, but never catch up missed frames.
            timing.next_frame =
                timing.next_frame != Clock::time_point{} && now - timing.next_frame < period ? timing.next_frame + period : now + period;
        }
    }

    void record_editor_frame(ID3D12GraphicsCommandList& commands, FrameInput const& input, SceneWork const& work, FrameTiming& timing,
                             UiScriptState& script_state) {
        workspace_.set_presentation_rate(timing.present_seconds > 0.0 ? 1.0 / timing.present_seconds : 0.0);
        if (work.render) {
            update_render_timing(timing);
        }
        if (work.render || work.refresh_overlay) {
            auto const     size = input.viewport;
            XMFLOAT2 const viewport{static_cast<float>(size.cx), static_cast<float>(size.cy)};
            overlay_.clear();
            if (frame_.output != Output::ShadowMap) {
                draw_view_orientation(camera_, viewport, overlay_);
                draw_component_guides(current_.document, current_.selection.id, camera_, viewport, overlay_);
            }
            if (auto const gizmo = viewport_gizmo(viewport)) {
                draw_transform_gizmo(*gizmo, viewport, transform_tool_, move_ ? move_->active_axis() : std::nullopt, overlay_);
            }
            auto const* selection = selection_bounds_ ? &*selection_bounds_ : nullptr;
            if (work.render) {
                renderer_.record(camera_, frame_, selection, overlay_);
                scene_extent_ = size;
                scene_dirty_ = ui::Dirty::None;
                workspace_.set_timings(renderer_.timings(), renderer_.frame_plan(), renderer_.path_samples());
            } else {
                renderer_.record_preview_overlay(selection, overlay_);
            }
            overlay_dirty_ = false;
        }

        auto const                    preview = renderer_.preview_texture();
        std::vector<ui::ImageBinding> images{
            {.id = Workspace::viewport_texture, .resource = preview.resource, .format = PreviewTexture::format}};
        auto const& draw = workspace_.draw_list();
        thumbnails_.append(graphics_, commands, draw, workspace_, images);
        auto const destination = graphics_.begin_back_buffer();
        compositor_.record(commands, destination, static_cast<unsigned>(input.client.cx), static_cast<unsigned>(input.client.cy), input.dpi,
                           draw, images);
        graphics_.end_back_buffer();
        graphics_.submit(true, false);
        auto const present = Clock::now();
        if (timing.last_present != Clock::time_point{}) {
            auto const elapsed = std::chrono::duration<double>(present - timing.last_present).count();
            timing.present_seconds = timing.present_seconds > 0.0 ? std::lerp(timing.present_seconds, elapsed, 0.15) : elapsed;
        }
        timing.last_present = present;
        if (work.render) {
            scene_submission_ = graphics_.last_submission();
            ++script_state.scene_frames;
        }
        scene_waits_for_ui_ = !work.render && input.viewport.cx > 0 && input.viewport.cy > 0;
        ++script_state.presented;
        timing.ready_frame_event = nullptr;
        workspace_.consume_present_dirty();
        present_dirty_ = false;
    }

    struct ViewportNavigation {
        Camera camera;
        Camera bookmark;
    };

    void sync_asset_tool_view(ToolWindow& tool) {
        auto const* record = current_.database->find(tool.asset);
        tool.workspace.set_view(record ? wide(record->name) : L"Asset", project_name(), assets_dirty(), TransformTool::Select,
                                history_.can_undo(), history_.can_redo(), frame_, preferences_, static_cast<bool>(native_project_));
    }

    void sync_asset_tool(ToolWindow& tool) {
        tool.workspace.set_native_assets(*current_.database);
        sync_asset_tool_view(tool);
    }

    void open_asset_document(assets::AssetId asset) {
        if (!current_.database->find(asset)) {
            throw std::invalid_argument("The asset is no longer in the project.");
        }
        auto const detached = std::ranges::find_if(tool_windows_, [&](auto const& tool) { return tool->asset == asset && !tool->closing; });
        if (detached == tool_windows_.end()) {
            workspace_.open_asset_document(asset);
        } else {
            (*detached)->window.show(activate_tool_windows_);
        }
    }

    void detach_asset_document(assets::AssetId asset) {
        if (!current_.database->find(asset)) {
            throw std::invalid_argument("The asset is no longer in the project.");
        }
        auto const detached = std::ranges::find_if(tool_windows_, [&](auto const& tool) { return tool->asset == asset && !tool->closing; });
        if (detached != tool_windows_.end()) {
            (*detached)->window.show(activate_tool_windows_);
            return;
        }
        auto tool = std::make_unique<ToolWindow>(window_.handle(), graphics_, asset);
        tool->workspace.set_asset_preview_lookup([this](assets::AssetId id) { return thumbnails_.status(id); });
        tool->workspace.restore_asset_document_view(asset, workspace_.asset_document_view(asset));
        sync_asset_tool(*tool);
        tool->window.show(activate_tool_windows_);
        tool_windows_.push_back(std::move(tool));
        workspace_.close_asset_document(asset);
    }

    void record_tool_frames() {
        static_cast<void>(std::erase_if(
            tool_windows_, [&](auto const& tool) { return tool->closing && graphics_.submission_complete(tool->submission); }));
        for (auto& tool : tool_windows_) {
            if (tool->closing || IsIconic(tool->window.handle()) != FALSE) {
                continue;
            }
            auto const client = tool->window.client_size();
            auto const dpi = tool->window.dpi_scale();
            if (client.cx <= 0 || client.cy <= 0) {
                continue;
            }
            tool->workspace.poll();
            tool->workspace.resize(static_cast<float>(client.cx) / dpi, static_cast<float>(client.cy) / dpi);
            tool->dirty = tool->window.take_redraw() || tool->dirty;
            tool->dirty = tool->workspace.consume_present_dirty() || tool->dirty;
            if (!tool->dirty || !graphics_.submission_complete(tool->submission)) {
                continue;
            }
            auto const width = static_cast<unsigned>(client.cx);
            auto const height = static_cast<unsigned>(client.cy);
            if (tool->surface->needs_resize(width, height)) {
                tool->surface->resize(width, height);
                tool->ready = false;
            }
            if (auto const event = tool->surface->frame_ready_event(); !tool->ready && event != nullptr) {
                tool->ready = WaitForSingleObject(event, 0U) == WAIT_OBJECT_0;
                if (!tool->ready) {
                    continue;
                }
            }
            auto const& draw = tool->workspace.draw_list();
            if (auto* commands = graphics_.try_begin_frame()) {
                std::vector<ui::ImageBinding> images;
                thumbnails_.append(graphics_, *commands, draw, tool->workspace, images);
                auto const destination = graphics_.begin_back_buffer(*tool->surface);
                compositor_.record(*commands, destination, width, height, dpi, draw, images);
                graphics_.end_back_buffer();
                graphics_.submit(*tool->surface, false);
                tool->submission = graphics_.last_submission();
                tool->ready = false;
                tool->dirty = false;
            }
        }
    }

    struct ParkedLevelFile {
        std::wstring                              name;
        std::filesystem::path                     path;
        std::optional<scene::NativeLevelSnapshot> saved{};
        std::uint64_t                             saved_revision = 0ULL;
        std::optional<ViewportNavigation>         navigation{};
    };

    ui::Point dip_point(POINT point) const {
        auto const dpi = window_.dpi_scale();
        return {.x = static_cast<float>(point.x) / dpi, .y = static_cast<float>(point.y) / dpi};
    }

    static std::shared_ptr<assets::AssetDatabase const> load_asset_catalog(assets::NativeAssetStore const& store) {
        return std::make_shared<assets::AssetDatabase const>(store.load_catalog());
    }

    void set_asset_catalog(assets::AssetId selected = {}, bool const reset_selection = false) {
        thumbnails_.set_database(current_.database);
        workspace_.set_native_assets(*current_.database, selected, reset_selection);
        if (reset_selection) {
            workspace_.close_settings();
        }
        for (auto& tool : tool_windows_) {
            if (!tool->asset) {
                tool->closing |= reset_selection;
                continue;
            }
            if (reset_selection || !current_.database->find(tool->asset)) {
                tool->closing = true;
            } else if (!tool->closing) {
                sync_asset_tool(*tool);
            }
        }
        refresh_content_paths();
        refresh_asset_references(workspace_.reference_target());
    }

    void refresh_content_paths() {
        if (!native_project_) {
            workspace_.set_project_content({}, {}, {});
            return;
        }
        auto const&                        descriptor = native_project_->descriptor();
        auto const&                        store = native_project_->asset_store();
        std::vector<std::filesystem::path> roots;
        for (auto const& root : descriptor.layout.content_roots) {
            roots.push_back(native_project_->path().parent_path() / root);
        }
        auto const levels_root = native_project_->levels_directory();
        if (std::ranges::none_of(roots, [&](auto const& root) {
                auto const relative = levels_root.lexically_relative(root);
                return !relative.empty() && *relative.begin() != L"..";
            })) {
            roots.push_back(levels_root);
        }
        std::vector<ContentAssetPath>             paths;
        std::unordered_set<std::filesystem::path> drawn;
        for (auto const& record : current_.database->records()) {
            auto const* saved = store.find(record.id);
            auto const  path = saved ? store.edited_path(record.id, record.name, record.folder)
                                     : store.asset_folder_path(record.folder) / (assets::asset_id_string(record.id) + ".tasset");
            paths.push_back({record.id, path});
            drawn.insert(path);
        }
        for (auto const& saved : store.entries()) {
            if (!drawn.contains(saved.path)) {
                paths.push_back({{}, saved.path});
            }
        }
        workspace_.set_project_content(std::move(roots), std::move(paths), descriptor.startup_level);
    }

    void refresh_asset_references(assets::AssetId asset, bool const report = false) {
        if (!asset) {
            return;
        }
        try {
            auto const drafts = reference_drafts();
            workspace_.set_project_references(
                asset, scene::find_project_references(native_project_.get(), asset, current_.database.get(), drafts), report);
        } catch (...) {
            workspace_.set_project_references(asset, std::nullopt, report);
            if (report) {
                throw;
            }
        }
    }

    scene::LevelDraft const& parked_level(assets::AssetId id) const {
        auto const* draft = history_.parked_level(id);
        if (draft == nullptr) {
            throw std::logic_error("Missing in-memory draft for parked level.");
        }
        return *draft;
    }

    std::vector<scene::ProjectLevelDraft> reference_drafts() const {
        std::vector<scene::ProjectLevelDraft> drafts{
            {.id = current_level_reference(), .name = utf8(name_), .path = path_, .document = &current_.document}};
        for (auto const& [id, file] : parked_files_) {
            drafts.push_back({.id = file.saved ? file.saved->level.id : id,
                              .name = utf8(file.name),
                              .path = file.path,
                              .document = &parked_level(id).document});
        }
        return drafts;
    }

    assets::AssetId current_level_reference() const { return native_level_ ? native_level_->level.id : current_.level; }

    void list_native_levels() {
        native_levels_ = native_project_->levels();
        auto const append_draft = [&](assets::AssetId key, std::filesystem::path const& path, std::wstring_view const name) {
            if (!path.empty() && !std::ranges::contains(native_levels_, path, &scene::NativeLevelEntry::path)) {
                native_levels_.push_back({.metadata = {.id = key, .name = utf8(name), .revision = 0ULL}, .path = path});
            }
        };
        if (!native_level_) {
            append_draft(current_.level, path_, name_);
        }
        for (auto const& [key, file] : parked_files_) {
            if (!file.saved) {
                append_draft(key, file.path, file.name);
            }
        }
        std::ranges::sort(native_levels_, {}, &scene::NativeLevelEntry::path);
        project_.scenes.clear();
        for (auto const& level : native_levels_) {
            project_.scenes.push_back(level.path);
        }
        workspace_.set_project_levels(native_levels_);
    }

    void open_native(std::filesystem::path const& path) {
        bool const project_file = scene::is_native_project(path);
        auto const descriptor = project_file ? std::optional(path) : scene::find_native_project(path);
        if (!descriptor) {
            throw std::runtime_error("The level must be inside its native project's Levels directory.");
        }
        bool const changed_project = !native_project_ || native_project_->path() != *descriptor || project_file;
        auto       next_project = changed_project ? std::make_unique<scene::NativeProject>(*descriptor) : nullptr;
        auto&      project = next_project ? *next_project : *native_project_;
        auto const startup = project.startup_level();
        auto const destination = project_file ? startup : path;
        if (!changed_project) {
            if (destination != path_) {
                auto const cached = std::ranges::find_if(parked_files_, [&](auto const& item) { return item.second.path == destination; });
                if (cached != parked_files_.end()) {
                    visit_level(cached->first, {});
                } else {
                    auto       level = project.read_level(destination);
                    auto const level_name = level.level.name.empty() ? level.path.stem().wstring() : wide(level.level.name);
                    auto       document = level.level.document;
                    visit_level(assets::new_asset_id(), std::move(document),
                                ParkedLevelFile{.name = level_name, .path = destination, .saved = std::move(level)});
                }
            }
            workspace_.set_status(L"Opened level " + name_);
            workspace_.show_level_document();
            return;
        }
        auto       level = project.read_level(destination);
        auto       database = load_asset_catalog(project.asset_store());
        auto       settings = std::make_shared<scene::ProjectRenderSettings const>(project.descriptor().render_settings);
        auto const name = level.level.name.empty() ? level.path.stem().wstring() : wide(level.level.name);
        establish(level.level.document, name, level.path, level.path, database, settings);
        native_project_ = std::move(next_project);
        project_ = {};
        project_.name = native_project_->descriptor().name;
        project_path_ = native_project_->path();
        saved_database_ = std::move(database);
        saved_project_settings_ = std::move(settings);
        native_revisions_ = scene::project_asset_revisions(*native_project_);
        thumbnails_.clear();
        native_level_ = std::move(level);
        project_.startup_scene = startup;
        list_native_levels();
        set_asset_catalog({}, true);
        workspace_.set_status((project_file ? L"Opened project " : L"Opened level ") + (project_file ? project_name() : name_));
        sync_view();
    }

    void open(std::filesystem::path const& source) {
        auto const path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
        if (scene::is_native_project(path) || scene::is_native_level(path)) {
            open_native(path);
        } else if (scene::is_gltf(path)) {
            begin_native_import(path, assets::AssetKind::StaticMesh);
        } else {
            throw std::invalid_argument("Open a .tproject or .tlevel file, or import a glTF or GLB.");
        }
    }

    void establish(LevelDocument document, std::wstring name, std::filesystem::path destination, std::filesystem::path source,
                   std::shared_ptr<assets::AssetDatabase const>        database = {},
                   std::shared_ptr<scene::ProjectRenderSettings const> settings = {}) {
        if (!database) {
            database = current_.database;
        }
        auto const frame = effective_frame(settings.get());
        viewport_world_ = scene::evaluate_world(document, *database);
        camera_ = bookmark_ = default_viewport_camera(viewport_world_.bounds);
        viewport_world_.camera = camera_;
        renderer_.set_world(viewport_world_, renderer::frame_needs_ray_scene(frame));
        renderer_.reset_surface_history();
        scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
        hidden_objects_.clear();
        viewport_scene_ = {};
        frame_ = frame;
        history_.reset(current_,
                       {.document = std::move(document), .database = std::move(database), .project_settings = std::move(settings)});
        parked_files_.clear();
        ++project_session_;
        content_imports_.clear();
        move_.reset();
        saved_revision_ = current_.revision;
        ++scene_session_;
        name_ = std::move(name);
        path_ = std::move(destination);
        active_scene_ = std::move(source);
        native_level_.reset();
        workspace_.set_status({});
        sync_document();
        thumbnails_.set_database(current_.database);
        workspace_.set_native_assets(*current_.database);
        workspace_.set_scene_session(scene_session_);
    }

    ViewportNavigation publish_new_level_view(Edit const& staged) {
        auto const frame = effective_frame(staged.project_settings.get());
        auto       world = scene::evaluate_world(staged.document, *staged.database);
        auto const found = parked_files_.find(staged.level);
        auto const framed = default_viewport_camera(world.bounds);
        auto const initial = found == parked_files_.end() ? std::nullopt : found->second.navigation;
        auto const navigation = initial.value_or(ViewportNavigation{framed, framed});
        world.camera = navigation.camera;
        renderer_.set_world(world, renderer::frame_needs_ray_scene(frame));
        viewport_world_ = std::move(world);
        hidden_objects_.clear();
        viewport_scene_ = {};
        renderer_.reset_surface_history();
        frame_ = frame;
        scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
        return navigation;
    }

    void activate_level_file(ParkedLevelFile file, ViewportNavigation const& navigation) {
        path_ = active_scene_ = std::move(file.path);
        name_ = std::move(file.name);
        saved_revision_ = file.saved_revision;
        native_level_ = std::move(file.saved);
        camera_ = navigation.camera;
        bookmark_ = navigation.bookmark;
        workspace_.set_scene_session(++scene_session_);
    }

    void visit_level(assets::AssetId key, LevelDocument document, std::optional<ParkedLevelFile> new_file = std::nullopt) {
        auto const         previous = current_.level;
        ViewportNavigation navigation{};
        history_.visit(current_, {.document = std::move(document), .level = key},
                       [&](Edit const& staged) { navigation = publish_new_level_view(staged); });
        parked_files_.insert_or_assign(previous, ParkedLevelFile{.name = std::move(name_),
                                                                 .path = std::move(path_),
                                                                 .saved = std::move(native_level_),
                                                                 .saved_revision = saved_revision_,
                                                                 .navigation = ViewportNavigation{camera_, bookmark_}});
        if (new_file) {
            new_file->saved_revision = current_.revision;
        } else {
            new_file = std::move(parked_files_.extract(key).mapped());
        }
        activate_level_file(std::move(*new_file), navigation);
        list_native_levels();
        sync_document();
    }

    bool dirty() const { return current_.revision != saved_revision_ || (move_ && move_->changed); }

    bool assets_dirty() const { return current_.database != saved_database_; }

    scene::ProjectRenderSettings const& project_render_settings() const {
        static scene::ProjectRenderSettings const defaults;
        return current_.project_settings ? *current_.project_settings : defaults;
    }

    bool project_settings_dirty() const { return saved_project_settings_ && project_render_settings() != *saved_project_settings_; }

    struct PendingSettingsWrite {
        scene::ProjectRenderSettings settings;
        assets::NativeDocumentWrite  document;
    };

    std::optional<PendingSettingsWrite> prepare_settings_write() const {
        if (!project_settings_dirty()) {
            return std::nullopt;
        }
        auto const& settings = project_render_settings();
        return std::optional<PendingSettingsWrite>{std::in_place, settings, native_project_->settings_write(settings)};
    }

    void accept_settings_write(std::optional<PendingSettingsWrite>& write) {
        if (!write) {
            return;
        }
        native_project_->accept_settings_write(std::move(write->settings), std::move(write->document.contents));
        saved_project_settings_ = current_.project_settings;
    }

    bool save_native_level(bool const use_picker) {
        if (!native_project_) {
            return save_project();
        }
        auto destination = path_;
        if (use_picker || !native_level_ || destination.empty()) {
            auto const suggestion = native_project_->levels_directory() / (name_ + L".tlevel");
            destination = window_.select_scene_destination(suggestion.wstring());
        }
        if (destination.empty()) {
            return false;
        }
        auto       settings = prepare_settings_write();
        auto const documents = settings ? std::span<assets::NativeDocumentWrite const>(&settings->document, 1ULL)
                                        : std::span<assets::NativeDocumentWrite const>{};
        native_level_ =
            scene::save_project_level(*native_project_, destination, current_.document, native_level_ ? &*native_level_ : nullptr,
                                      *saved_database_, *current_.database, native_revisions_, documents);
        accept_settings_write(settings);
        saved_database_ = current_.database;
        active_scene_ = path_ = native_level_->path;
        name_ = wide(native_level_->level.name);
        saved_revision_ = current_.revision;
        list_native_levels();
        set_asset_catalog();
        workspace_.set_status(L"Saved " + path_.filename().wstring());
        sync_view();
        return true;
    }

    bool save_project() {
        if (native_project_) {
            auto                                     settings = prepare_settings_write();
            std::vector<assets::NativeDocumentWrite> documents;
            if (settings) {
                documents.push_back(settings->document);
            }
            std::optional<scene::PreparedLevelSave>                           active;
            std::vector<std::pair<assets::AssetId, scene::PreparedLevelSave>> parked;
            if (dirty()) {
                active = scene::prepare_level_save(*native_project_, path_, current_.document, native_level_ ? &*native_level_ : nullptr);
                documents.push_back(active->write);
            }
            for (auto const& [id, file] : parked_files_) {
                auto const& draft = parked_level(id);
                if (draft.revision == file.saved_revision) {
                    continue;
                }
                auto prepared = scene::prepare_level_save(*native_project_, file.path, draft.document, file.saved ? &*file.saved : nullptr);
                documents.push_back(prepared.write);
                parked.emplace_back(id, std::move(prepared));
            }
            scene::write_project_changes(*native_project_, *saved_database_, *current_.database, native_revisions_, documents);
            accept_settings_write(settings);
            saved_database_ = current_.database;
            if (active) {
                native_level_ = active->take_snapshot();
                saved_revision_ = current_.revision;
            }
            for (auto& [id, prepared] : parked) {
                auto& file = parked_files_.at(id);
                file.saved = prepared.take_snapshot();
                file.saved_revision = parked_level(id).revision;
            }
            list_native_levels();
            set_asset_catalog();
            workspace_.set_status(L"Saved project");
            sync_view();
            return true;
        }
        auto const destination = window_.select_project_destination(L"Project.tproject");
        if (destination.empty()) {
            return false;
        }

        scene::create_native_project(destination, utf8(destination.stem().wstring()), {.name = "Main", .document = current_.document},
                                     *current_.database);
        native_project_ = std::make_unique<scene::NativeProject>(destination);
        saved_project_settings_ = current_.project_settings =
            std::make_shared<scene::ProjectRenderSettings const>(native_project_->descriptor().render_settings);
        project_path_ = native_project_->path();
        native_level_ = native_project_->read_level(native_project_->startup_level());
        project_.name = native_project_->descriptor().name;
        name_ = wide(native_level_->level.name);
        project_.startup_scene = active_scene_ = path_ = native_level_->path;
        saved_database_ = current_.database;
        saved_revision_ = current_.revision;
        native_revisions_ = scene::project_asset_revisions(*native_project_);
        list_native_levels();
        set_asset_catalog();
        workspace_.set_status(L"Saved " + destination.filename().wstring());
        sync_view();
        return true;
    }

    using Continuation = std::function<void()>;

    void confirm_leave(std::wstring message, std::function<bool()> save_action, Continuation proceed) {
        workspace_.show_prompt(L"Unsaved changes", std::move(message),
                               [this, save_action = std::move(save_action), proceed = std::move(proceed)](unsigned answer) mutable {
                                   enqueue_dialog_action(
                                       [&] {
                                           return [this, answer, save_action = std::move(save_action),
                                                   proceed = std::move(proceed)]() mutable {
                                               transition_prompt_ = false;
                                               if (answer == 1U || (answer == 0U && save_action())) {
                                                   proceed();
                                               }
                                           };
                                       },
                                       true);
                               });
        transition_prompt_ = true;
    }

    void finish_before_leaving(Continuation proceed) {
        finish_move(false);
        if (!dirty()) {
            proceed();
            return;
        }
        confirm_leave(L"Save changes to \u201C" + name_ + L"\u201D before leaving?", [this] { return save(false); }, std::move(proceed));
    }

    bool save(bool const use_picker) {
        finish_move(false);
        return save_native_level(use_picker);
    }

    void finish_before_project_change(Continuation proceed) {
        finish_move(false);
        bool const has_parked_changes = std::ranges::any_of(
            parked_files_, [&](auto const& entry) { return parked_level(entry.first).revision != entry.second.saved_revision; });
        if (dirty() || assets_dirty() || project_settings_dirty() || has_parked_changes) {
            confirm_leave(L"Save project and Level drafts before leaving?", [this] { return save_project(); }, std::move(proceed));
        } else {
            proceed();
        }
    }

    bool import_pending() const { return pending_native_import_.has_value(); }

    void begin_native_import(std::filesystem::path const& source, assets::AssetKind kind, assets::AssetId existing = {},
                             bool const managed_source = false, bool const relink = false) {
        if (source.empty() || import_pending()) {
            return;
        }
        auto const  path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
        auto const* record = current_.database->find(existing);
        bool const  managed =
            managed_source || (record && record->import_provenance && record->import_provenance->mode == assets::ImportSourceMode::Managed);
        auto task = std::async(std::launch::async, assets::read_native_import, path, kind, managed);
        pending_native_import_ =
            PendingNativeImport{.source = path,
                                .options =
                                    {
                                        .project_root = native_project_ ? native_project_->path().parent_path() : std::filesystem::path{},
                                        .existing = existing,
                                        .mode = managed_source ? std::optional(assets::ImportSourceMode::Managed) : std::nullopt,
                                        .refresh = static_cast<bool>(existing),
                                        .relink = relink,
                                    },
                                .project_session = project_session_,
                                .result = std::move(task)};
        workspace_.set_assets_busy(true);
        workspace_.set_status((existing ? L"Reimporting " : L"Importing ") + path.filename().wstring());
    }

    void publish_native_import(assets::AssetDatabase edited, assets::NativeImportResult result, std::filesystem::path const& source,
                               bool refresh) {
        change_native_assets(std::move(edited), result.asset, refresh);
        for (auto const& note : result.diagnostics) {
            core::log(core::LogLevel::Warning, "assets", note);
        }
        workspace_.set_status(result.diagnostics.empty() ? (refresh ? L"Reimported " : L"Imported ") + source.filename().wstring()
                                                         : wide(result.diagnostics.front()));
    }

    void finish_native_import() {
        if (!pending_native_import_ || pending_native_import_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        auto pending = std::move(*pending_native_import_);
        pending_native_import_.reset();
        workspace_.set_assets_busy(false);
        if (pending.project_session != project_session_) {
            return;
        }
        try {
            auto edited = *current_.database;
            auto result = assets::apply_native_import(edited, pending.result.get(), pending.options);
            if (pending.options.existing) {
                result.asset = pending.options.existing;
            }
            if (result.replace_hierarchy) {
                auto const staged = std::make_shared<ReimportConfirmation>(std::move(edited), std::move(result), std::move(pending.source));
                workspace_.show_prompt(
                    L"Reimport Composition",
                    L"The existing composition may contain edits. Preserve it or replace it with the imported hierarchy.",
                    [this, staged](unsigned answer) {
                        enqueue_dialog_action([&] { return [this, staged, answer] { complete_reimport(*staged, answer); }; }, true);
                    },
                    L"Preserve", L"Replace");
                transition_prompt_ = true;
                return;
            }
            publish_native_import(std::move(edited), std::move(result), pending.source, pending.options.refresh);
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "assets", "Import failed: {}", error.what());
            workspace_.set_status(wide(error.what()));
        }
    }

    void complete_reimport(ReimportConfirmation& staged, unsigned answer) {
        transition_prompt_ = false;
        if (answer > 1U) {
            return;
        }
        if (answer == 1U) {
            assets::replace_imported_hierarchy(staged.edited, std::move(staged.result.replace_hierarchy.value()));
            staged.result.diagnostics.insert(staged.result.diagnostics.begin(), "Replaced the imported composition hierarchy.");
        } else {
            staged.result.diagnostics.insert(staged.result.diagnostics.begin(), "Preserved the existing composition hierarchy.");
        }
        publish_native_import(std::move(staged.edited), std::move(staged.result), staged.source, true);
    }

    void change_native_assets(assets::AssetDatabase database, assets::AssetId selected, bool affects_scene,
                              std::optional<LevelDocument> authored = std::nullopt,
                              std::optional<Selection>     authored_selection = std::nullopt) {
        finish_move(false);
        auto       next = std::make_shared<assets::AssetDatabase const>(std::move(database));
        auto       document = authored ? std::move(*authored) : current_.document;
        auto const selection = authored_selection.value_or(current_.selection);
        history_.commit(current_,
                        {.document = std::move(document),
                         .selection = selection,
                         .database = std::move(next),
                         .project_settings = current_.project_settings},
                        authored.has_value(), [&](Edit const& staged) {
                            if (affects_scene) {
                                publish_scene(staged.document, renderer::frame_needs_ray_scene(frame_), staged.database.get());
                            }
                        });
        if (affects_scene) {
            sync_document();
        } else {
            sync_view();
        }
        set_asset_catalog(selected);
        workspace_.set_status(L"Project assets edited");
    }

    void place_native(assets::AssetId asset, std::optional<ui::Point> drop = {}) {
        auto     document = current_.document;
        XMFLOAT3 position{};
        XMStoreFloat3(&position, XMLoadFloat3(&camera_.position) + camera_.forward() * 3.0F);
        if (drop) {
            auto const rect = workspace_.viewport_rect();
            XMFLOAT3   normal{};
            XMStoreFloat3(&normal, camera_.forward());
            if (auto const point =
                    viewport_plane_point(camera_, {drop->x - rect.x, drop->y - rect.y}, {rect.width, rect.height}, position, normal)) {
                position = *point;
            }
        }
        auto const entity = scene::place_asset(document, *current_.database, asset, position);
        change(std::move(document), {entity});
    }

    void dispatch_native_asset(AssetEvent const& event) {
        using enum AssetAction;
        if (transition_prompt_ || (event.scene_session && event.scene_session != scene_session_)) {
            return;
        }
        switch (event.action) {
            case SetEntityProperty:
                edit_entity_property(event);
                break;
            case AddComponent:
                edit_component(event, scene::ComponentOperation::Attach);
                break;
            case CreateEntity: {
                auto const descriptor =
                    std::ranges::find(scene::entity_template_descriptors, event.property, &scene::EntityTemplateDescriptor::key);
                if (descriptor == scene::entity_template_descriptors.end()) {
                    throw std::invalid_argument("Unknown entity creation template.");
                }
                add(descriptor->kind);
                break;
            }
            case RemoveComponent:
                edit_component(event, scene::ComponentOperation::Remove);
                break;
            case MakeActive:
                edit_component(event, scene::ComponentOperation::Activate);
                break;
            case ViewFromCamera:
                set_viewport_camera(scene::evaluate_entity_camera(current_.document, event.entity));
                break;
            case AlignCameraToView:
                align_camera_to_viewport(event.entity);
                break;
            case AssignMesh: {
                auto document = current_.document;
                if (scene::assign_entity_mesh(document, *current_.database, event.entity, event.reference)) {
                    change(std::move(document), {event.entity});
                }
                break;
            }
            case Import:
                choose_native_import(event);
                break;
            case Save:
                save_project();
                break;
            case OpenLevel:
                open_native_level(event.asset);
                break;
            case OpenAssetDocument:
                open_asset_document(event.asset);
                break;
            case DetachAssetDocument:
                detach_asset_document(event.asset);
                break;
            case DockAssetDocument:
                for (auto& tool : tool_windows_) {
                    if (tool->asset == event.asset) {
                        workspace_.restore_asset_document_view(event.asset, tool->workspace.asset_document_view(event.asset));
                        tool->closing = true;
                    }
                }
                workspace_.open_asset_document(event.asset);
                break;
            case RelocateLevel:
            case DuplicateLevel:
            case DeleteLevel:
                edit_level_file(event);
                break;
            case BrowseRefresh:
            case BrowseOpen:
            case BrowseCreateFolder:
            case BrowseRename:
            case BrowseDuplicate:
            case BrowseDelete:
            case BrowseMove:
                edit_content_file(event);
                break;
            case FindReferences:
                refresh_asset_references(event.asset, true);
                break;
            case NavigateReference:
                if (event.project_reference) {
                    navigate_project_reference(*event.project_reference);
                }
                break;
            case Reimport:
            case Relink:
                reimport_native_asset(event);
                break;
            case Place:
                place_native(event.asset, event.viewport_drop);
                break;
            case SetEnvironment: {
                if (event.entity != 0U) {
                    auto document = current_.document;
                    if (scene::assign_entity_environment_texture(document, *current_.database, event.entity, event.asset)) {
                        change(std::move(document), {event.entity});
                    }
                    break;
                }
                auto const* current = scene::authored_environment(current_.document);
                auto        environment = current ? *current : scene::Environment{};
                environment.texture = event.asset;
                change_environment(environment);
                break;
            }
            default:
                apply_native_asset_edit(event);
                break;
        }
    }

    void edit_entity_property(AssetEvent const& event) {
        if (event.scene_session != scene_session_) {
            return;
        }
        auto       document = current_.document;
        auto const text = event.value ? std::optional(utf8(*event.value)) : std::nullopt;
        try {
            if (scene::apply_property_edit(document, {.entity = event.entity, .property = event.property, .value = text})) {
                change(std::move(document), current_.selection);
            }
        } catch (...) {
            sync_inspector();
            throw;
        }
    }

    void edit_component(AssetEvent const& event, scene::ComponentOperation operation) {
        auto document = current_.document;
        scene::edit_entity_component(document, event.entity, operation, event.property, event.reference,
                                     event.value ? std::filesystem::path(*event.value) : std::filesystem::path{});
        change(std::move(document), {event.entity});
    }

    std::filesystem::path select_asset_source(assets::AssetKind kind) {
        switch (kind) {
            case assets::AssetKind::Texture2D:
                return window_.select_material_texture();
            case assets::AssetKind::EnvironmentTexture:
                return window_.select_environment();
            default:
                return window_.select_mesh_asset();
        }
    }

    void choose_native_import(AssetEvent const& event) {
        if (import_pending()) {
            return;
        }
        auto const source = event.value ? std::filesystem::path(*event.value) : select_asset_source(event.kind);
        begin_native_import(source, event.kind, {}, event.managed_source);
    }

    void open_native_level(assets::AssetId id) {
        if (!native_project_) {
            throw std::runtime_error("Open a project first.");
        }
        list_native_levels();
        auto const level = std::ranges::find_if(native_levels_, [id](auto const& entry) { return entry.metadata.id == id; });
        if (level == native_levels_.end()) {
            throw std::runtime_error("Select a project Level.");
        }
        open(level->path);
    }

    static std::filesystem::path content_name(std::optional<std::wstring> const& input) {
        auto const value = std::filesystem::path(input.value_or(L""));
        if (value.empty() || value != value.filename() || value == L"." || value == L"..") {
            throw std::invalid_argument("Enter a single file or folder name.");
        }
        return value;
    }

    void edit_level_file(AssetEvent const& event) {
        if (!native_project_) {
            throw std::invalid_argument("Open a project to organize Levels.");
        }
        namespace fs = std::filesystem;
        auto const level = std::ranges::find_if(native_levels_, [&](auto const& entry) { return entry.metadata.id == event.asset; });
        if (level == native_levels_.end() || level->metadata.revision == 0ULL) {
            throw std::invalid_argument("Save the Level before changing its file.");
        }
        auto const  source_path = level->path;
        auto const  opened = std::ranges::find_if(parked_files_, [&](auto const& pair) { return pair.second.path == source_path; });
        bool const  active = path_ == source_path;
        auto const* loaded = active && native_level_                                 ? &*native_level_
                             : opened != parked_files_.end() && opened->second.saved ? &*opened->second.saved
                                                                                     : nullptr;
        auto const  source = loaded ? *loaded : native_project_->read_level(source_path);
        bool const  unsaved =
            active ? dirty() : opened != parked_files_.end() && parked_level(opened->first).revision != opened->second.saved_revision;
        if (event.action == AssetAction::DeleteLevel) {
            if (unsaved) {
                throw std::invalid_argument("Save or undo this Level's changes before deleting it.");
            }
            if (active) {
                auto const fallback = event.reference ? event.reference : native_project_->descriptor().startup_level;
                if (fallback == event.asset) {
                    throw std::invalid_argument("Select a replacement startup Level first.");
                }
                open_native_level(fallback);
            }
            scene::delete_project_level(*native_project_, source, event.reference);
            auto const parked = std::ranges::find_if(parked_files_, [&](auto const& pair) { return pair.second.path == source_path; });
            if (parked != parked_files_.end()) {
                history_.forget_parked_level(parked->first);
                parked_files_.erase(parked);
            }
            project_.startup_scene = native_project_->startup_level();
        } else {
            auto                       destination = source_path;
            std::optional<std::string> name;
            if (!event.destination.empty() || event.property == "folder") {
                auto const folder = event.destination.empty() ? fs::path(event.value.value_or(L"")) : event.destination;
                auto const checked = native_project_->checked_content_path(folder);
                if (!fs::is_directory(checked)) {
                    throw std::invalid_argument("Choose an existing project folder.");
                }
                destination = checked / source_path.filename();
            } else {
                auto filename = content_name(event.value);
                if (!scene::is_native_level(filename)) {
                    filename += L".tlevel";
                }
                destination = source_path.parent_path() / filename;
                name = utf8(filename.stem().wstring());
            }
            bool const duplicate = event.action == AssetAction::DuplicateLevel;
            if (duplicate && unsaved) {
                throw std::invalid_argument("Save the Level's changes before duplicating it.");
            }
            if (!duplicate && destination == source_path && (!name || *name == source.level.name)) {
                return;
            }
            auto prepared = duplicate ? scene::prepare_level_duplicate(*native_project_, source, destination, std::move(name))
                                      : scene::prepare_level_relocation(*native_project_, source, destination, std::move(name));
            scene::write_project_changes(*native_project_, *saved_database_, *saved_database_, native_revisions_,
                                         std::span(&prepared.write, 1U));
            if (!duplicate) {
                auto snapshot = prepared.take_snapshot();
                if (active) {
                    active_scene_ = path_ = snapshot.path;
                    name_ = wide(snapshot.level.name);
                    native_level_ = std::move(snapshot);
                } else if (opened != parked_files_.end()) {
                    opened->second.path = snapshot.path;
                    opened->second.name = wide(snapshot.level.name);
                    opened->second.saved = std::move(snapshot);
                }
                if (project_.startup_scene == source_path) {
                    project_.startup_scene = destination;
                }
            }
        }
        list_native_levels();
        set_asset_catalog();
        sync_view();
    }

    void edit_content_file(AssetEvent const& event) {
        namespace fs = std::filesystem;
        if (!native_project_) {
            throw std::invalid_argument("Open a project to organize files.");
        }
        auto const native = [](fs::path const& path) {
            return scene::is_native_level(path) || scene::is_native_project(path) ||
                   CompareStringOrdinal(path.extension().c_str(), -1, L".tasset", -1, TRUE) == CSTR_EQUAL;
        };
        auto const regular = [&](fs::path const& path) {
            auto const resolved = native_project_->checked_content_path(path);
            bool const mount = std::ranges::any_of(native_project_->descriptor().layout.content_roots, [&](auto const& root) {
                auto const full = native_project_->path().parent_path() / root;
                return CompareStringOrdinal(resolved.c_str(), -1, full.c_str(), -1, TRUE) == CSTR_EQUAL;
            });
            if (native(resolved) || mount || resolved == native_project_->levels_directory()) {
                throw std::invalid_argument("Use the asset or Level command for native documents. Content roots cannot be changed here.");
            }
            return resolved;
        };
        auto const require_free = [](fs::path const& path) {
            if (fs::exists(path)) {
                throw std::invalid_argument("An item with that name already exists.");
            }
        };
        if (event.action == AssetAction::BrowseCreateFolder) {
            auto const destination = regular(event.path / content_name(event.value));
            require_free(destination);
            fs::create_directory(destination);
        } else if (event.action != AssetAction::BrowseRefresh) {
            auto const source = regular(event.path);
            if (event.action == AssetAction::BrowseOpen) {
                window_.open_document(source);
                return;
            }
            bool const directory = fs::is_directory(source);
            auto const destination_path = [&] {
                auto const target = event.destination.empty() ? fs::path(event.value.value_or(L"")) : event.destination;
                return regular(event.action == AssetAction::BrowseMove ? native_project_->checked_content_path(target) / source.filename()
                                                                       : source.parent_path() / content_name(event.value));
            };
            if (directory && (event.action == AssetAction::BrowseRename || event.action == AssetAction::BrowseMove)) {
                auto const destination = destination_path();
                if (destination != source) {
                    relocate_content_folder(source, destination);
                }
                return;
            }
            if (directory) {
                for (auto const& item : fs::recursive_directory_iterator(source)) {
                    auto const flags = GetFileAttributesW(item.path().c_str());
                    if (native(item.path()) || flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT) != 0UL) {
                        throw std::invalid_argument(
                            "Use individual native document commands to duplicate or delete them. Folder operations cannot traverse links.");
                    }
                }
            }
            if (event.action == AssetAction::BrowseDelete) {
                fs::remove_all(source);
            } else {
                auto const destination = destination_path();
                if (destination == source) {
                    return;
                }
                require_free(destination);
                auto const inside = destination.lexically_relative(source);
                if (directory && !inside.empty() && *inside.begin() != L"..") {
                    throw std::invalid_argument("A folder cannot be placed inside itself.");
                }
                if (event.action == AssetAction::BrowseDuplicate) {
                    fs::copy(source, destination, directory ? fs::copy_options::recursive : fs::copy_options::none);
                } else {
                    fs::rename(source, destination);
                }
            }
        }
        refresh_content_paths();
    }

    void relocate_content_folder(std::filesystem::path const& source, std::filesystem::path const& destination) {
        using Catalog = scene::AuthoringHistory::AssetCatalog;
        using std::filesystem::path;
        finish_move(false);
        auto const path_after_move = [&](path const& original) { return assets::path_after_folder_move(original, source, destination); };
        auto&      store = native_project_->asset_store();
        auto const inside = [&](auto const& entry) { return path_after_move(entry.path).has_value(); };
        bool const contains_native = std::ranges::any_of(store.entries(), inside) || std::ranges::any_of(native_levels_, inside);
        bool const parked_dirty = std::ranges::any_of(
            parked_files_, [&](auto const& item) { return parked_level(item.first).revision != item.second.saved_revision; });
        if (contains_native && (dirty() || parked_dirty || assets_dirty())) {
            throw std::invalid_argument("Save project assets and Level drafts before moving a folder containing native documents.");
        }

        std::vector<std::pair<path*, path>> paths;
        auto const                          stage_path = [&](path& original) {
            if (auto target = path_after_move(original)) {
                paths.emplace_back(&original, std::move(*target));
            }
        };
        stage_path(path_);
        stage_path(active_scene_);
        stage_path(project_.startup_scene);
        std::vector<scene::NativeLevelSnapshot const*> levels;
        auto const                                     stage_level = [&](scene::NativeLevelSnapshot& level) {
            levels.push_back(&level);
            stage_path(level.path);
        };
        if (native_level_) {
            stage_level(*native_level_);
        }
        for (auto& [_, file] : parked_files_) {
            stage_path(file.path);
            if (file.saved) {
                stage_level(*file.saved);
            }
        }

        auto const remap_catalog = [&](Catalog const& catalog) -> Catalog {
            auto const                       records = catalog->records();
            std::vector<assets::AssetRecord> rebased;
            for (std::size_t index = 0; index < records.size(); ++index) {
                if (auto target = path_after_move(store.asset_folder_path(records[index].folder))) {
                    if (rebased.empty()) {
                        rebased.assign(records.begin(), records.end());
                    }
                    rebased[index].folder = store.asset_folder(*target);
                }
            }
            return rebased.empty() ? catalog : std::make_shared<assets::AssetDatabase const>(assets::AssetDatabase::from_records(rebased));
        };
        history_.remap_asset_catalogs(current_, saved_database_, remap_catalog,
                                      [&] { native_project_->relocate_content_folder(source, destination, levels); });
        for (auto& [original, target] : paths) {
            original->swap(target);
        }
        workspace_.remap_content_paths(source, destination);
        list_native_levels();
        set_asset_catalog();
        sync_view();
        workspace_.set_status(L"Moved project folder.");
    }

    void navigate_project_reference(scene::ProjectReference const& reference) {
        if (reference.kind == scene::ProjectReferenceKind::Asset) {
            if (!current_.database->find(reference.owner)) {
                throw std::invalid_argument("The referenced asset is no longer in the project.");
            }
            open_asset_document(reference.owner);
            return;
        }
        if (reference.owner != current_level_reference()) {
            open_native_level(reference.owner);
        }
        if (reference.owner != current_level_reference() ||
            !std::ranges::contains(current_.document.objects, reference.entity, &scene::SceneObject::id)) {
            throw std::invalid_argument("The Level entity is no longer available.");
        }
        workspace_.show_reference_entity();
        select({reference.entity});
    }

    void reimport_native_asset(AssetEvent const& event) {
        auto const* record = current_.database->find(event.asset);
        if (!record || record->source.empty()) {
            throw std::runtime_error("This asset has no external source.");
        }
        auto const kind = record->kind();
        bool const relink = event.action == AssetAction::Relink;
        auto       source = record->source;
        if (relink) {
            bool const gltf = kind == assets::AssetKind::StaticMesh || kind == assets::AssetKind::Material ||
                              kind == assets::AssetKind::Composition || record->source_key.starts_with("texture:");
            if (event.value) {
                source = std::filesystem::path(*event.value);
            } else if (gltf) {
                source = window_.select_mesh_asset();
            } else {
                source = kind == assets::AssetKind::Texture2D ? window_.select_material_texture() : window_.select_environment();
            }
        }
        begin_native_import(source, kind, record->id, false, relink);
    }

    void apply_native_asset_edit(AssetEvent const& event) {
        using enum AssetAction;
        if (event.action == Delete && native_project_) {
            auto const drafts = reference_drafts();
            for (auto const& reference :
                 scene::find_project_references(native_project_.get(), event.asset, current_.database.get(), drafts)) {
                if (reference.kind == scene::ProjectReferenceKind::Level && reference.owner != current_level_reference()) {
                    throw std::invalid_argument("A Level refers to this asset: " + reference.name);
                }
            }
        }
        auto const operation = [&] {
            switch (event.action) {
                case Create:
                    return scene::AssetOperation::Create;
                case Duplicate:
                    return scene::AssetOperation::Duplicate;
                case Rename:
                    return scene::AssetOperation::Rename;
                case Move:
                    return scene::AssetOperation::Move;
                case Delete:
                    return scene::AssetOperation::Delete;
                case SetMaterialParent:
                    return scene::AssetOperation::SetMaterialParent;
                case SetMaterialParameter:
                    return scene::AssetOperation::SetMaterialParameter;
                case SetMaterialTexture:
                    return scene::AssetOperation::SetMaterialTexture;
                case SetMeshSlotMaterial:
                    return scene::AssetOperation::SetMeshSlotMaterial;
                case SetTextureColorSpace:
                    return scene::AssetOperation::SetTextureColorSpace;
                case SetTextureCompression:
                    return scene::AssetOperation::SetTextureCompression;
                case SetTextureMipmaps:
                    return scene::AssetOperation::SetTextureMipmaps;
                case AssignMaterial:
                    return scene::AssetOperation::AssignMaterial;
                case CreateSlotInstance:
                    return scene::AssetOperation::CreateSlotInstance;
                case SetMeshCollision:
                    return scene::AssetOperation::SetMeshCollision;
                case SetMeshBuildSetting:
                    return scene::AssetOperation::SetMeshBuildSetting;
                case UpdateComposition:
                    return scene::AssetOperation::UpdateComposition;
                case SetCompositionProperty:
                    return scene::AssetOperation::SetCompositionProperty;
                default:
                    throw std::logic_error("Unexpected asset authoring operation.");
            }
        }();
        auto database = *current_.database;
        auto document = current_.document;
        auto value = event.value ? std::optional(utf8(*event.value)) : std::nullopt;
        if (event.action == Move && !event.destination.empty() && native_project_) {
            value = utf8(native_project_->asset_store().asset_folder(event.destination).generic_wstring());
        }
        auto const result = scene::apply_asset_edit(document, database,
                                                    {.operation = operation,
                                                     .asset = event.asset,
                                                     .reference = event.reference,
                                                     .kind = event.kind,
                                                     .property = event.property,
                                                     .value = std::move(value),
                                                     .slot = event.slot,
                                                     .entity = event.entity,
                                                     .texture = event.texture_binding});
        if (!result.changed) {
            return;
        }
        if (event.action == AssignMaterial) {
            change(std::move(document), current_.selection);
            return;
        }
        change_native_assets(std::move(database), result.selected, result.affects_world,
                             result.level_changed ? std::optional(std::move(document)) : std::nullopt);
    }

    std::wstring project_name() const { return project_.name.empty() ? project_path_.stem().wstring() : wide(project_.name); }

    void sync_view() {
        workspace_.set_view(name_, project_name(), dirty() || project_settings_dirty(), transform_tool_, history_.can_undo(),
                            history_.can_redo(), frame_, preferences_, static_cast<bool>(native_project_));
        for (auto& tool : tool_windows_) {
            if (tool->asset && !tool->closing) {
                sync_asset_tool_view(*tool);
            }
        }
        project_.dirty_scenes.clear();
        for (auto const& [id, file] : parked_files_) {
            if (parked_level(id).revision != file.saved_revision) {
                project_.dirty_scenes.push_back(file.path);
            }
        }
        std::ranges::sort(project_.dirty_scenes);
        workspace_.set_project_scene_tabs(project_, active_scene_);
    }

    FrameOptions effective_frame(scene::ProjectRenderSettings const* settings) const {
        auto frame = frame_options(settings ? scene::resolve_render_settings(*settings).values : scene::RenderSettings{});
        frame.output = frame_.output;
        frame.continuous_reference = true;
        frame.ambient_occlusion = frame.ambient_occlusion && !no_ao_override_;
        return frame;
    }

    void apply_editor_preferences() {
        graphics_.set_vsync(preferences_.vsync);
        sync_view();
        sync_inspector();
        workspace_.set_status({});
        save_preferences();
    }

    void save_preferences() {
        try {
            if (preferences_path_.empty()) {
                preferences_path_ = editor_preferences_path();
            }
            save_editor_preferences(preferences_path_, preferences_);
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not save editor preferences: {}", error.what());
            workspace_.set_status(L"Applied for this session. " + wide(error.what()));
        }
    }

    void sync_document() {
        sync_outliner();
        sync_inspector();
        sync_view();
        refresh_asset_references(workspace_.reference_target());
    }

    void sync_outliner() { workspace_.set_scene(current_.document, viewport_scene_.hidden); }

    void publish_scene(LevelDocument const& document, bool ray_scene, assets::AssetDatabase const* database = nullptr) {
        auto staged = viewport_scene(document, hidden_objects_);
        auto world = scene::evaluate_world(staged.document(document), database ? *database : *current_.database);
        world.camera = camera_;
        renderer_.set_world(world, ray_scene);
        viewport_world_ = std::move(world);
        viewport_scene_ = std::move(staged);
        scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
    }

    void change_viewport_visibility(std::unordered_set<scene::EntityId> hidden) {
        auto staged = viewport_scene(current_.document, hidden);
        auto world = scene::evaluate_world(staged.document(current_.document), *current_.database);
        world.camera = camera_;
        renderer_.set_world(world, renderer::frame_needs_ray_scene(frame_));
        hidden_objects_ = std::move(hidden);
        viewport_world_ = std::move(world);
        viewport_scene_ = std::move(staged);
        renderer_.reset_surface_history();
        sync_outliner();
        sync_outline(selection_index());
        scene_dirty_ = scene_dirty_ | ui::Dirty::View;
    }

    void toggle_object_visibility(int const index) {
        if (index < 0 || static_cast<std::size_t>(index) >= current_.document.objects.size()) {
            return;
        }
        auto       hidden = hidden_objects_;
        auto const id = current_.document.objects[index].id;
        if (!hidden.erase(id)) {
            if (viewport_scene_.is_hidden(index)) {
                workspace_.set_status(L"Show the parent to reveal this entity.");
                return;
            }
            hidden.insert(id);
        }
        change_viewport_visibility(std::move(hidden));
    }

    int selection_index() const { return selection_index(current_.selection); }

    int selection_index(Selection selection) const {
        if (selection.id == 0ULL) {
            return no_selection;
        }
        auto const& objects = current_.document.objects;
        auto const  selected = std::ranges::find(objects, selection.id, &SceneObject::id);
        return selected == objects.end() ? no_selection : static_cast<int>(selected - objects.begin());
    }

    void sync_inspector() {
        int const index = selection_index();
        sync_outline(index);
        workspace_.set_inspector(current_.document, index);
    }

    void sync_outline(int const index) {
        selection_bounds_.reset();
        selection_world_.reset();
        if (index >= 0 && !viewport_scene_.is_hidden(index)) {
            scene::SceneTransforms const transforms(current_.document);
            auto const                   world = transforms.world(index);
            selection_bounds_ = entity_bounds(viewport_world_, current_.document, transforms, static_cast<std::size_t>(index));
            XMStoreFloat4x4(&selection_world_.emplace(), world);
        }
    }

    std::optional<TransformGizmo> viewport_gizmo(XMFLOAT2 viewport) const {
        if (transform_tool_ == TransformTool::Select || !selection_world_ || frame_.output == Output::ShadowMap) {
            return std::nullopt;
        }
        auto const& world = move_ && transform_tool_ != TransformTool::Move ? move_->world_start : *selection_world_;
        return make_transform_gizmo(camera_, XMLoadFloat4x4(&world), viewport, transform_tool_, local_transform_);
    }

    void frame_selection() {
        if (!selection_bounds_) {
            return;
        }
        auto const size = window_.viewport_size();
        if (size.cx <= 0 || size.cy <= 0) {
            return;
        }
        auto const  min = XMLoadFloat3(&selection_bounds_->min);
        auto const  max = XMLoadFloat3(&selection_bounds_->max);
        auto const  center = (max + min) * 0.5F;
        float const radius = std::max(0.15F, XMVectorGetX(XMVector3Length(max - min)) * 0.5F);
        auto const  projection = camera_.projection(static_cast<float>(size.cx) / static_cast<float>(size.cy));
        float const scale = std::max(XMVectorGetX(projection.r[0]), XMVectorGetY(projection.r[1]));
        float const distance = radius * std::sqrt(1.0F + scale * scale) * 1.1F + camera_.near_distance_m;
        XMStoreFloat3(&camera_.position, center - camera_.forward() * distance);
        renderer_.reset_surface_history();
        scene_dirty_ = scene_dirty_ | ui::Dirty::View;
        window_.focus_scene();
    }

    void select(Selection selection) {
        current_.selection = selection;
        sync_inspector();
        overlay_dirty_ = true;
    }

    void change(LevelDocument document, Selection selection) {
        history_.commit(current_,
                        {.document = std::move(document),
                         .selection = selection,
                         .database = current_.database,
                         .project_settings = current_.project_settings},
                        true, [&](Edit const& staged) {
                            publish_scene(staged.document, renderer::frame_needs_ray_scene(frame_), staged.database.get());
                        });
        scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
        workspace_.set_status({});
        sync_document();
    }

    void restore(scene::HistoryDirection direction) {
        finish_move(false);
        auto const         prior_level = current_.level;
        auto const         prior_database = current_.database;
        auto               frame = frame_;
        ViewportNavigation navigation{};
        if (!history_.restore(current_, direction, [&](Edit const& staged) {
                frame = effective_frame(staged.project_settings.get());
                if (staged.level != prior_level) {
                    navigation = publish_new_level_view(staged);
                } else {
                    publish_scene(staged.document, renderer::frame_needs_ray_scene(frame), staged.database.get());
                }
            })) {
            return;
        }
        frame_ = frame;
        if (current_.level != prior_level) {
            parked_files_.insert_or_assign(prior_level, ParkedLevelFile{.name = std::move(name_),
                                                                        .path = std::move(path_),
                                                                        .saved = std::move(native_level_),
                                                                        .saved_revision = saved_revision_,
                                                                        .navigation = ViewportNavigation{camera_, bookmark_}});
            activate_level_file(std::move(parked_files_.extract(current_.level).mapped()), navigation);
            list_native_levels();
        }
        workspace_.set_status({});
        sync_document();
        if (current_.database != prior_database) {
            set_asset_catalog();
        }
    }

    void change_project_settings(scene::ProjectRenderSettings settings) {
        if (!native_project_ || settings == project_render_settings()) {
            return;
        }
        scene::validate_project_render_settings(settings);
        auto next = current_;
        next.project_settings = std::make_shared<scene::ProjectRenderSettings const>(std::move(settings));
        auto const frame = effective_frame(next.project_settings.get());
        history_.commit(current_, std::move(next), false, [&](Edit const& staged) {
            if (renderer::frame_needs_ray_scene(frame) && !renderer::frame_needs_ray_scene(frame_)) {
                publish_scene(staged.document, true, staged.database.get());
            }
        });
        frame_ = frame;
        scene_dirty_ = scene_dirty_ | ui::Dirty::View;
        workspace_.set_status(L"Project settings edited");
        sync_view();
    }

    static Camera default_viewport_camera(Bounds const& bounds) {
        Camera     camera{.yaw = 0.4F, .pitch = -0.2F};
        auto const minimum = XMLoadFloat3(&bounds.min);
        auto const maximum = XMLoadFloat3(&bounds.max);
        auto const center = minimum * 0.5F + maximum * 0.5F;
        auto const half_extent = maximum * 0.5F - minimum * 0.5F;
        XMFLOAT3   extents{};
        XMStoreFloat3(&extents, half_extent);
        auto const radius = std::hypot(static_cast<double>(extents.x), extents.y, extents.z);
        auto const distance = radius > 0.0 ? radius * 2.7 : 5.0;
        auto const far_distance = distance + radius * 2.0;
        if (std::isfinite(far_distance) && far_distance < std::numeric_limits<float>::max()) {
            camera.near_distance_m = static_cast<float>(std::clamp(distance * 0.01, static_cast<double>(std::numeric_limits<float>::min()),
                                                                   static_cast<double>(Camera::near_clip)));
            camera.far_distance_m = static_cast<float>(std::max(far_distance, static_cast<double>(Camera::far_clip)));
            XMStoreFloat3(&camera.position, center - camera.forward() * static_cast<float>(distance));
        } else {
            XMStoreFloat3(&camera.position, center);
        }
        return camera;
    }

    void set_viewport_camera(Camera next) {
        if (next.near_distance_m != camera_.near_distance_m) {
            auto world = viewport_world_;
            world.camera = next;
            renderer_.set_world(std::move(world), renderer::frame_needs_ray_scene(frame_));
        }
        camera_ = next;
        viewport_world_.camera = next;
        renderer_.reset_surface_history();
        scene_dirty_ = scene_dirty_ | ui::Dirty::View;
        window_.focus_scene();
    }

    void align_camera_to_viewport(scene::EntityId const id) {
        auto const found = std::ranges::find(current_.document.objects, id, &scene::SceneObject::id);
        if (found == current_.document.objects.end() || !found->components.camera) {
            throw std::invalid_argument("Select an entity with a Camera component.");
        }
        auto document = current_.document;
        scene::set_world_view(document, id, camera_);
        change(std::move(document), {id});
        workspace_.set_status(L"Aligned Camera to viewport.");
    }

    void change_environment(scene::Environment const& environment) {
        auto document = current_.document;
        if (auto const* current = scene::authored_environment(document);
            (current != nullptr ? *current : scene::Environment{}) == environment) {
            return;
        }
        scene::set_level_environment(document, *current_.database, environment);
        change(std::move(document), current_.selection);
    }

    void add(scene::EntityTemplate kind) {
        auto     document = current_.document;
        auto     database = *current_.database;
        XMFLOAT3 position{};
        XMStoreFloat3(&position, XMLoadFloat3(&camera_.position) + camera_.forward() * 5.0F);
        if (kind == scene::EntityTemplate::Group || kind == scene::EntityTemplate::Box || kind == scene::EntityTemplate::Column) {
            position.y = std::max(kind == scene::EntityTemplate::Box ? 0.5F : 0.0F, position.y);
        }
        Selection const selection{scene::create_entity(document, database, kind, position)};
        if (database.records().size() == current_.database->records().size()) {
            change(std::move(document), selection);
        } else {
            change_native_assets(std::move(database), {}, true, std::move(document), selection);
        }
    }

    void new_level() {
        auto document = scene::create_default_level(scene::evaluate_scene_camera(current_.document));
        if (native_project_) {
            auto const directory = native_project_->levels_directory();
            auto       name = std::wstring(L"Untitled");
            auto       destination = directory / (name + L".tlevel");
            for (unsigned suffix = 2U;
                 std::filesystem::exists(destination) || std::ranges::contains(native_levels_, destination, &scene::NativeLevelEntry::path);
                 ++suffix) {
                name = std::format(L"Untitled {}", suffix);
                destination = directory / (name + L".tlevel");
            }
            visit_level(assets::new_asset_id(), std::move(document), ParkedLevelFile{.name = name, .path = destination});
        } else {
            establish(std::move(document), L"Untitled", {}, {}, current_.database, current_.project_settings);
        }
        set_asset_catalog();
    }

    void remove_selection() {
        int const index = selection_index();
        if (index < 0) {
            return;
        }
        auto document = current_.document;
        scene::remove_entity(document, document.objects[index].id);
        change(std::move(document), {});
    }

    void parent_selection(int const parent_index) {
        int const   index = selection_index();
        auto const& source = current_.document.objects;
        if (index < 0 || parent_index < -1 || (parent_index >= 0 && static_cast<std::size_t>(parent_index) >= source.size())) {
            return;
        }
        auto const parent = parent_index < 0 ? 0ULL : source[parent_index].id;
        if (source[index].parent == parent) {
            return;
        }
        auto document = current_.document;
        scene::reparent(document, source[index].id, parent);
        change(std::move(document), current_.selection);
    }

    void capture() {
        auto const        index = static_cast<unsigned>(frame_.output);
        auto const* const shadow_name = techniques[static_cast<unsigned>(frame_.technique)].file_stem;
        auto const        path = window_.select_capture(name_ + L"-" + shadow_name + L"-" + outputs[index].file_stem + L".png");
        SIZE const        size = window_.viewport_size();
        if (path.empty() || size.cx <= 0 || size.cy <= 0) {
            return;
        }
        auto const width = static_cast<unsigned>(size.cx);
        auto const height = static_cast<unsigned>(size.cy);
        renderer_.resize(width, height);
        renderer_.draw(camera_, frame_);
        platform::write_png(path, width, height, renderer_.capture());
        workspace_.set_status(L"Saved " + path.filename().wstring());
        overlay_dirty_ = true;
    }

    void choose_scene_file() {
        auto path = window_.select_scene();
        if (path.empty()) {
            return;
        }
        if (scene::is_gltf(path)) {
            begin_native_import(path, assets::AssetKind::StaticMesh);
            return;
        }

        auto const absolute = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
        bool const project_file = scene::is_native_project(absolute);
        auto const owner = project_file ? std::optional(absolute) : scene::find_native_project(absolute);
        auto       complete = [this, path = std::move(path)] { open(path); };
        if (project_file || !owner || *owner != project_path_) {
            finish_before_project_change(std::move(complete));
        } else {
            complete();
        }
    }

    void close_project_scene_tab(int index) {
        auto closing = active_scene_;
        if (index >= 0 && static_cast<std::size_t>(index) < project_.scenes.size()) {
            open(project_.scenes[static_cast<std::size_t>(index)]);
        } else if (!native_project_ && dirty()) {
            auto const pending = std::make_shared<std::filesystem::path const>(std::move(closing));
            finish_before_leaving([this, pending] {
                new_level();
                workspace_.hide_project_scene_tab(*pending);
            });
            return;
        } else {
            new_level();
        }
        workspace_.hide_project_scene_tab(closing);
    }

    void set_transform_tool(TransformTool tool) {
        transform_tool_ = tool;
        workspace_.set_status({});
        sync_view();
        overlay_dirty_ = true;
        window_.focus_scene();
    }

    void toggle_transform_option(Action action) {
        if (transform_tool_ == TransformTool::Select) {
            return;
        }
        if (action == Action::ToggleTransformSpace) {
            local_transform_ = !local_transform_;
        } else {
            snap_transform_ = !snap_transform_;
        }
        workspace_.set_transform_options(local_transform_, snap_transform_);
        workspace_.set_status({});
        overlay_dirty_ = true;
        window_.focus_scene();
    }

    ToolWindow* settings_window() const {
        auto const it = std::ranges::find_if(tool_windows_, [](auto const& tool) { return !tool->asset && !tool->closing; });
        return it == tool_windows_.end() ? nullptr : it->get();
    }

    std::unique_ptr<ToolWindow> create_settings_window() {
        auto tool = std::make_unique<ToolWindow>(window_.handle(), graphics_, assets::AssetId{});
        tool->window.title(L"Settings");
        return tool;
    }

    void open_settings(bool project_tab) {
        if (auto* tool = settings_window()) {
            if (project_tab) {
                tool->workspace.select_settings_tab(true);
            }
            tool->window.show(activate_tool_windows_);
            return;
        }
        if (workspace_.settings_open()) {
            if (project_tab) {
                workspace_.select_settings_tab(true);
            }
            return;
        }
        auto tool = create_settings_window();
        auto expected = std::make_shared<std::optional<scene::ProjectRenderSettings>>();
        if (native_project_) {
            *expected = project_render_settings();
        }
        tool->workspace.show_settings(
            preferences_, *expected,
            [this](EditorPreferences preferences) {
                ui_callbacks_.emplace_back([this, preferences]() mutable {
                    preferences.workspace = preferences_.workspace;
                    preferences_ = preferences;
                    apply_editor_preferences();
                });
            },
            [this, session = project_session_, expected](scene::ProjectRenderSettings settings) {
                if (session != project_session_ || !native_project_ || project_render_settings() != **expected) {
                    throw std::runtime_error("Project settings changed. Reopen Settings to edit the current values.");
                }
                ui_callbacks_.emplace_back([this, session, expected, settings = std::move(settings)]() mutable {
                    if (session == project_session_ && project_render_settings() == **expected) {
                        change_project_settings(std::move(settings));
                        *expected = project_render_settings();
                    }
                });
            });
        tool->workspace.select_settings_tab(project_tab);
        tool->window.show(activate_tool_windows_);
        tool_windows_.push_back(std::move(tool));
    }

    void toggle_settings_host() {
        if (auto* tool = settings_window()) {
            tool->workspace.transfer_settings(workspace_, false);
            tool->closing = true;
        } else if (workspace_.settings_open()) {
            auto detached = create_settings_window();
            workspace_.transfer_settings(detached->workspace, true);
            detached->window.show(activate_tool_windows_);
            tool_windows_.push_back(std::move(detached));
        }
    }

    void close_settings() {
        if (auto* tool = settings_window()) {
            tool->workspace.close_settings();
            tool->closing = true;
        } else {
            workspace_.close_settings();
        }
    }

    void set_view_output(int index) {
        if (index < 0 || static_cast<std::size_t>(index) >= outputs.size()) {
            return;
        }
        auto frame = frame_;
        frame.output = static_cast<Output>(index);
        if (renderer::frame_needs_ray_scene(frame) && !renderer::frame_needs_ray_scene(frame_)) {
            publish_scene(current_.document, true);
        }
        if (frame_.output != frame.output && core::log_enabled(core::LogLevel::Debug)) {
            core::log_format(core::LogLevel::Debug, "editor", "Viewport view: {}", utf8(outputs[static_cast<std::size_t>(index)].name));
        }
        frame_ = frame;
        scene_dirty_ = scene_dirty_ | ui::Dirty::View;
        workspace_.set_status({});
        sync_view();
    }

    void dispatch(Event const& event) {
        if (transition_prompt_ || (event.scene_session && event.scene_session != scene_session_)) {
            return;
        }
        finish_move(false);
        switch (event.action) {
            case Action::Open:
                workspace_.show_open_menu();
                break;
            case Action::AddMenu:
                workspace_.show_add_menu();
                break;
            case Action::ViewModeMenu:
                workspace_.show_view_picker();
                break;
            case Action::ToggleViewportFocus:
                workspace_.toggle_viewport_focus();
                break;
            case Action::SearchOutliner:
                workspace_.search_outliner();
                break;
            case Action::SaveWorkspaceLayout:
                preferences_.workspace = workspace_.layout_preferences();
                save_preferences();
                break;
            case Action::FrameSelection:
                frame_selection();
                break;
            case Action::ToggleObjectVisibility:
                toggle_object_visibility(event.scene_session ? selection_index({event.entity}) : event.index);
                break;
            case Action::ShowAllObjects:
                change_viewport_visibility({});
                break;
            case Action::OpenFile:
                choose_scene_file();
                break;
            case Action::NewScene:
                if (native_project_) {
                    new_level();
                } else {
                    finish_before_leaving([this] { new_level(); });
                }
                break;
            case Action::ProjectScenes:
                workspace_.show_project_scenes(project_, active_scene_, event.index != 0);
                break;
            case Action::ShowOutliner:
                workspace_.show_asset_browser(false);
                break;
            case Action::ShowAssets:
                workspace_.toggle_asset_browser();
                break;
            case Action::ToggleOutputLog:
                workspace_.toggle_output_log();
                break;
            case Action::ToggleDiagnostics:
                workspace_.toggle_diagnostics();
                break;
            case Action::OpenProjectScene:
                if (event.index >= 0 && static_cast<std::size_t>(event.index) < project_.scenes.size()) {
                    open(project_.scenes[event.index]);
                }
                break;
            case Action::CloseProjectSceneTab:
                close_project_scene_tab(event.index);
                break;
            case Action::Save:
                if (workspace_.editing_asset_document()) {
                    save_project();
                } else {
                    save(false);
                }
                break;
            case Action::SaveAs:
                save(true);
                break;
            case Action::SaveProject:
                save_project();
                break;
            case Action::Close:
                finish_before_project_change([this] { closed_ = true; });
                break;
            case Action::Undo:
                restore(scene::HistoryDirection::Undo);
                break;
            case Action::Redo:
                restore(scene::HistoryDirection::Redo);
                break;
            case Action::SelectTool:
                set_transform_tool(TransformTool::Select);
                break;
            case Action::MoveTool:
                set_transform_tool(TransformTool::Move);
                break;
            case Action::RotateTool:
                set_transform_tool(TransformTool::Rotate);
                break;
            case Action::ScaleTool:
                set_transform_tool(TransformTool::Scale);
                break;
            case Action::CombinedTool:
                set_transform_tool(TransformTool::Combined);
                break;
            case Action::ToggleTransformSpace:
            case Action::ToggleTransformSnap:
                toggle_transform_option(event.action);
                break;
            case Action::ChooseParent:
                workspace_.show_parent_menu(current_.document, selection_index());
                break;
            case Action::SetParent:
                if (event.entity) {
                    auto document = current_.document;
                    scene::reparent(document, event.entity, event.target_entity);
                    change(std::move(document), {event.entity});
                } else {
                    parent_selection(event.index);
                }
                break;
            case Action::DeleteObject:
                remove_selection();
                break;
            case Action::SelectObject:
                if (selection_index({event.entity}) >= 0) {
                    select({event.entity});
                }
                break;
            case Action::Capture:
                capture();
                break;
            case Action::Inspector:
                workspace_.show_panel(Workspace::Panel::Inspector);
                break;
            case Action::Settings:
            case Action::ProjectSettings:
                open_settings(event.action == Action::ProjectSettings);
                break;
            case Action::ToggleSettingsHost:
                toggle_settings_host();
                break;
            case Action::CloseSettings:
                close_settings();
                break;
            case Action::ResetWorkspaceLayout:
                workspace_.restore_layout({});
                preferences_.workspace = workspace_.layout_preferences();
                save_preferences();
                break;
            case Action::SetOutput:
                set_view_output(event.index);
                break;
            case Action::Bookmark:
                bookmark_ = camera_;
                workspace_.set_status(L"Camera bookmarked.");
                break;
            case Action::RestoreCamera:
            case Action::ResetCamera:
                set_viewport_camera(event.action == Action::RestoreCamera ? bookmark_ : default_viewport_camera(viewport_world_.bounds));
                break;
        }
    }

    void handle_keys() {
        for (unsigned index = 0U; index < std::min(viewport_outputs.size(), std::size_t{9ULL}); ++index) {
            if (window_.take_key('1' + index)) {
                dispatch({.action = Action::SetOutput, .index = static_cast<int>(viewport_outputs[index])});
            }
        }
        for (auto const& command : viewport_shortcuts()) {
            if (window_.take_key(command.key)) {
                dispatch({.action = command.action, .index = command.action == Action::ToggleObjectVisibility ? selection_index() : 0});
            }
        }
        if (window_.take_key(VK_ESCAPE)) {
            finish_move(true);
        }
    }

    bool update_camera(float const seconds) {
        auto const  mouse = window_.take_mouse_delta();
        auto const* focus = workspace_.semantic_tree().focused();
        if (focus && focus->role == ui::Role::TextField) {
            return false;
        }
        auto const key_axis = [this](int const positive, int const negative) {
            return (window_.down(positive) ? 1.0F : 0.0F) - (window_.down(negative) ? 1.0F : 0.0F);
        };
        float const forward = key_axis('W', 'S');
        float const right = key_axis('D', 'A');
        float const up = key_axis('E', 'Q');
        if (move_ || (mouse.x == 0 && mouse.y == 0 && forward == 0.0F && right == 0.0F && up == 0.0F)) {
            return false;
        }
        float const speed = preferences_.camera_speed_mps * (seconds * (window_.down(VK_SHIFT) ? 3.0F : 1.0F));
        camera_.turn(static_cast<float>(mouse.x) * 0.0035F, static_cast<float>(-mouse.y) * 0.0035F);
        camera_.move(forward * speed, right * speed, up * speed);
        return true;
    }

    void handle_pointer(platform::PointerEvent event, SIZE size) {
        XMFLOAT2 const pixel{static_cast<float>(event.point.x), static_cast<float>(event.point.y)};
        XMFLOAT2 const viewport{static_cast<float>(size.cx), static_cast<float>(size.cy)};
        if (event.phase == PointerPhase::Cancel) {
            finish_move(true);
        } else if (event.phase == PointerPhase::Press) {
            if (frame_.output == Output::ShadowMap) {
                workspace_.set_status(L"The shadow map uses the light's view. Select objects in the Outliner.");
                return;
            }
            if (auto const gizmo = viewport_gizmo(viewport)) {
                if (begin_gizmo_drag(*gizmo, pixel, viewport)) {
                    return;
                }
            }
            select({pick_object(viewport_world_, camera_, pixel.x, pixel.y, viewport.x, viewport.y)});
            if (transform_tool_ == TransformTool::Move) {
                if (auto const gizmo = viewport_gizmo(viewport)) {
                    begin_plane_drag(*gizmo, pixel, viewport);
                }
            }
        } else if (move_) {
            if (auto const next = drag_delta(*move_, pixel, viewport); next && distinct_drag_delta(*next, move_->last_delta)) {
                update_move(*next);
            }
            if (event.phase == PointerPhase::Release) {
                finish_move(false);
            }
        }
    }

    void start_drag(TransformGizmo const& gizmo, DragConstraint constraint, TransformTool tool) {
        move_ = Move{.before = current_,
                     .entity = current_.selection.id,
                     .constraint = constraint,
                     .tool = tool,
                     .object_start = gizmo.origin,
                     .world_start = *selection_world_,
                     .span_m = gizmo.span_m};
        overlay_dirty_ = true;
    }

    void begin_plane_drag(TransformGizmo const& gizmo, XMFLOAT2 pixel, XMFLOAT2 viewport) {
        auto const& normal = gizmo.axes[1ULL].direction;
        if (auto const start = viewport_plane_point(camera_, pixel, viewport, gizmo.origin, normal)) {
            start_drag(gizmo,
                       PlaneDrag{.start = *start, .normal = normal, .x = gizmo.axes[0ULL].direction, .z = gizmo.axes[2ULL].direction},
                       TransformTool::Move);
        }
    }

    bool begin_gizmo_drag(TransformGizmo const& gizmo, XMFLOAT2 pixel, XMFLOAT2 viewport) {
        if (transform_tool_ == TransformTool::Combined) {
            if (hit_gizmo_center(gizmo, pixel)) {
                begin_plane_drag(gizmo, pixel, viewport);
            } else if (hit_scale_handle(gizmo, pixel)) {
                if (auto const axis = begin_axis_drag(gizmo, camera_, pixel, viewport)) {
                    start_drag(gizmo, *axis, TransformTool::Scale);
                }
            } else if (auto const rotation = begin_rotation_drag(gizmo, camera_, pixel, viewport)) {
                start_drag(gizmo, *rotation, TransformTool::Rotate);
            } else if (auto const axis = begin_axis_drag(gizmo, camera_, pixel, viewport)) {
                start_drag(gizmo, *axis, TransformTool::Move);
            }
            return move_.has_value();
        }
        if (transform_tool_ == TransformTool::Rotate) {
            auto const rotation = begin_rotation_drag(gizmo, camera_, pixel, viewport);
            if (!rotation) {
                return false;
            }
            start_drag(gizmo, *rotation, TransformTool::Rotate);
        } else if (hit_gizmo_center(gizmo, pixel)) {
            if (transform_tool_ == TransformTool::Scale) {
                start_drag(gizmo, UniformScaleDrag{pixel.y}, TransformTool::Scale);
            } else {
                begin_plane_drag(gizmo, pixel, viewport);
            }
        } else if (auto const axis = begin_axis_drag(gizmo, camera_, pixel, viewport)) {
            start_drag(gizmo, *axis, transform_tool_);
        } else {
            return false;
        }
        return true;
    }

    std::optional<XMFLOAT3> drag_delta(Move const& move, XMFLOAT2 pixel, XMFLOAT2 viewport) const {
        auto const snap = [&](float const value, float const step) { return snap_transform_ ? std::round(value / step) * step : value; };
        auto const scale_delta = [&](float const factor_delta) {
            auto const min_delta = snap_transform_ ? -0.9F : -0.99F;
            return XMFLOAT3{std::max(min_delta, snap(factor_delta, 0.1F)), 0.0F, 0.0F};
        };
        if (auto const* rotation = std::get_if<RotationDrag>(&move.constraint)) {
            auto const angle = rotation_drag_angle(*rotation, move.object_start, camera_, pixel, viewport);
            return angle ? std::optional{XMFLOAT3{snap(*angle, 15.0F), 0.0F, 0.0F}} : std::nullopt;
        }
        if (auto const* uniform = std::get_if<UniformScaleDrag>(&move.constraint)) {
            return scale_delta((uniform->start_y - pixel.y) / 74.0F);
        }
        auto const stored_delta = [](FXMVECTOR delta) {
            XMFLOAT3 result{};
            XMStoreFloat3(&result, delta);
            return result;
        };
        if (auto const* axis = std::get_if<AxisDrag>(&move.constraint)) {
            auto const distance = axis_drag_distance(*axis, move.object_start, camera_, pixel, viewport);
            if (!distance) {
                return std::nullopt;
            }
            if (move.tool == TransformTool::Scale) {
                return scale_delta(*distance / move.span_m);
            }
            return stored_delta(XMLoadFloat3(&axis->direction) * snap(*distance, 0.25F));
        }
        auto const& plane = std::get<PlaneDrag>(move.constraint);
        auto const  hit = viewport_plane_point(camera_, pixel, viewport, move.object_start, plane.normal);
        if (!hit) {
            return std::nullopt;
        }
        auto const offset = XMLoadFloat3(&*hit) - XMLoadFloat3(&plane.start);
        auto const x = XMLoadFloat3(&plane.x);
        auto const z = XMLoadFloat3(&plane.z);
        auto const step = [&](FXMVECTOR axis) { return snap(XMVectorGetX(XMVector3Dot(offset, axis)), .25F); };
        return stored_delta(x * step(x) + z * step(z));
    }

    void update_move(XMFLOAT3 delta) {
        int const index = selection_index({move_->entity});
        if (index < 0) {
            return;
        }
        try {
            bool const changed = distinct_drag_delta(delta, {});
            auto       document = move_->before.document;
            auto const space = local_transform_ ? scene::TransformSpace::Local : scene::TransformSpace::World;
            auto const axis = move_->active_axis();
            XMFLOAT3   world{};
            XMStoreFloat3(&world, XMLoadFloat3(&move_->object_start) + XMLoadFloat3(&delta));
            auto const factor = 1.0F + delta.x;
            if (changed) {
                if (move_->tool == TransformTool::Move) {
                    scene::set_world_position(document, move_->entity, world);
                } else if (move_->tool == TransformTool::Rotate) {
                    scene::rotate_entity(document, move_->entity, *axis, delta.x, space);
                } else {
                    std::array factors{factor, factor, factor};
                    if (axis) {
                        factors.fill(1.F);
                        factors[*axis] = factor;
                    }
                    scene::scale_entity(document, move_->entity, {factors[0ULL], factors[1ULL], factors[2ULL]}, space);
                }
            }
            publish_scene(document, renderer::frame_needs_ray_scene(frame_));
            current_.document = std::move(document);
            move_->last_delta = changed ? delta : XMFLOAT3{};
            move_->changed = changed;
            sync_outline(index);
            workspace_.update_drag(current_.document.objects[index], dirty());
            auto const* const mode = local_transform_ ? L"Local" : L"World";
            auto const        handle = axis ? std::wstring(1ULL, L"XYZ"[*axis]) : move_->tool == TransformTool::Move ? L"XZ" : L"XYZ";
            if (move_->tool == TransformTool::Move) {
                auto const format = [&](float const meters) { return scene::format_distance_meters(meters, preferences_.always_meters); };
                workspace_.set_status(std::format(L"{} {}    World position  X {}   Y {}   Z {}", mode, handle, format(world.x),
                                                  format(world.y), format(world.z)));
            } else if (move_->tool == TransformTool::Rotate) {
                workspace_.set_status(std::format(L"{} {}    Rotate {:.2f}°", mode, handle, delta.x));
            } else {
                workspace_.set_status(std::format(L"{} {}    Scale {:.3g}×", mode, handle, factor));
            }
            scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
        } catch (std::exception const& error) {
            workspace_.set_status(wide(error.what()));
        }
    }

    void finish_move(bool const cancel) {
        if (!move_) {
            return;
        }
        if (cancel && move_->changed) {
            publish_scene(move_->before.document, renderer::frame_needs_ray_scene(frame_));
        }
        auto move = std::move(*move_);
        move_.reset();
        if (cancel && move.changed) {
            current_ = std::move(move.before);
        } else if (move.changed) {
            history_.commit_preview(current_, std::move(move.before));
        }
        workspace_.set_status({});
        sync_document();
        overlay_dirty_ = true;
    }

    platform::Window                                                          window_;
    Workspace                                                                 workspace_;
    platform::UiAutomation                                                    automation_;
    graphics::Device                                                          graphics_;
    platform::SystemUtilization                                               utilization_;
    Renderer                                                                  renderer_;
    ui::D3D12Compositor                                                       compositor_;
    AssetThumbnails                                                           thumbnails_;
    std::vector<std::unique_ptr<ToolWindow>>                                  tool_windows_;
    bool                                                                      activate_tool_windows_ = true;
    std::vector<Event>                                                        window_events_;
    std::vector<std::function<void()>>                                        ui_callbacks_;
    Edit                                                                      current_;
    scene::AuthoringHistory                                                   history_;
    std::unordered_map<assets::AssetId, ParkedLevelFile, assets::AssetIdHash> parked_files_;
    std::optional<Move>                                                       move_;
    std::optional<Bounds>                                                     selection_bounds_;
    std::optional<XMFLOAT4X4>                                                 selection_world_;
    std::vector<OverlayTriangle>                                              overlay_;
    std::unordered_set<scene::EntityId>                                       hidden_objects_;
    ViewportScene                                                             viewport_scene_;
    scene::EvaluatedWorld                                                     viewport_world_;
    Camera                                                                    camera_, bookmark_;
    std::filesystem::path                                                     path_;
    std::filesystem::path                                                     active_scene_, project_path_;
    ProjectLevels                                                             project_;
    std::unique_ptr<scene::NativeProject>                                     native_project_;
    std::optional<scene::NativeLevelSnapshot>                                 native_level_;
    std::vector<scene::NativeLevelEntry>                                      native_levels_;
    scene::ProjectAssetRevisions                                              native_revisions_;
    std::optional<PendingNativeImport>                                        pending_native_import_;
    std::deque<std::filesystem::path>                                         content_imports_;
    std::shared_ptr<assets::AssetDatabase const>                              saved_database_;
    std::shared_ptr<scene::ProjectRenderSettings const>                       saved_project_settings_;
    std::uint64_t                                                             scene_session_ = 0ULL;
    std::uint64_t                                                             project_session_ = 0ULL;
    std::wstring                                                              name_;
    std::uint64_t                                                             saved_revision_ = 0ULL;
    FrameOptions                                                              frame_;
    EditorPreferences                                                         preferences_;
    std::filesystem::path                                                     preferences_path_;
    TransformTool                                                             transform_tool_ = TransformTool::Select;
    bool                                                                      local_transform_ = false;
    bool                                                                      snap_transform_ = false;
    ui::Dirty                                                                 scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
    SIZE                                                                      scene_extent_{};
    std::uint64_t                                                             scene_submission_ = 0ULL;
    bool                                                                      overlay_dirty_ = true;
    bool                                                                      present_dirty_ = true;
    bool                                                                      scene_waits_for_ui_ = false;
    bool                                                                      transition_prompt_ = false;
    bool                                                                      closed_ = false;
    bool                                                                      no_ao_override_ = false;
};
} // namespace

void run(std::filesystem::path const& assets, std::filesystem::path const& scene, bool const warp, bool const validation,
         bool const ambient_occlusion, std::filesystem::path const& ui_script) {
    Editor(assets, scene, warp, validation, ambient_occlusion).run(ui_script);
}
} // namespace tajs::editor
