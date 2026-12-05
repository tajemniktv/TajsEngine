#include "editor/editor.h"

#include "editor/asset_thumbnails.h"
#include "editor/editor_commands.h"
#include "editor/editor_shortcuts.h"
#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "editor/translate_gizmo.h"
#include "editor/ui_script.h"
#include "editor/workspace.h"
#include "engine/assets/gltf.h"
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/png.h"
#include "engine/platform/system_utilization.h"
#include "engine/platform/ui_automation.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/authoring.h"
#include "engine/scene/material_edit.h"
#include "engine/scene/material_properties.h"
#include "engine/scene/units.h"
#include "engine/ui/d3d12_compositor.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <future>
#include <deque>
#include <limits>
#include <stdexcept>
#include <utility>
#include <variant>

namespace tajs::editor {
namespace {
using namespace renderer;
using namespace DirectX;
using platform::PointerPhase;
using scene::Bounds;
using scene::Camera;
using scene::RenderSettings;
using scene::SceneDocument;
using scene::SceneObject;
using scene::Shape;

struct Selection {
    scene::EntityId id = 0;
    bool directional_light = false;
};

struct Edit {
    SceneDocument document;
    Selection selection;
    std::uint64_t revision = 0;
};

struct HistoryEntry {
    Edit snapshot;
    Selection return_selection;
};

struct Move {
    Edit before;
    scene::EntityId entity;
    std::variant<XMFLOAT3, TranslateConstraint> constraint;
    XMFLOAT3 object_start;
    XMFLOAT3 last_position;
    bool changed = false;
};

bool distinct_position(XMFLOAT3 a, XMFLOAT3 b) {
    return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z) > 0.0001f;
}

enum class AssetOperation { Place, Reimport };

using LoadedAsset = std::variant<SceneDocument, assets::GltfAsset>;

struct PendingAsset {
    AssetOperation operation;
    std::filesystem::path path;
    std::uint64_t scene_session;
    std::future<LoadedAsset> result;
};

struct RenderNumber {
    const char *name;
    float RenderSettings::*field;
    float minimum;
    float maximum;
    RenderParameter parameter = RenderParameter::Count;
    bool distance = false;
};

constexpr RenderNumber exposure{
    "Exposure (EV)", &RenderSettings::exposure_ev, RenderSettings::min_exposure_ev, RenderSettings::max_exposure_ev
};
constexpr std::array render_numbers{
    RenderNumber{"AO radius", &RenderSettings::ao_radius,
                 RenderSettings::min_ao_radius, RenderSettings::max_ao_radius, RenderParameter::AoRadius, true},
    RenderNumber{"AO strength", &RenderSettings::ao_intensity,
                 RenderSettings::min_ao_intensity, RenderSettings::max_ao_intensity, RenderParameter::AoIntensity},
    RenderNumber{"Reflection distance", &RenderSettings::reflection_range,
                 RenderSettings::min_reflection_range, RenderSettings::max_reflection_range,
                 RenderParameter::ReflectionRange, true},
    RenderNumber{"Reflection strength", &RenderSettings::reflection_strength,
                 RenderSettings::min_reflection_strength, RenderSettings::max_reflection_strength,
                 RenderParameter::ReflectionStrength},
    RenderNumber{"Shadow filter scale", &RenderSettings::shadow_filter_scale,
                 RenderSettings::min_shadow_filter_scale, RenderSettings::max_shadow_filter_scale,
                 RenderParameter::ShadowFilterScale},
    RenderNumber{"Probe spacing", &RenderSettings::probe_spacing, RenderSettings::min_probe_spacing,
                 RenderSettings::max_probe_spacing, RenderParameter::ProbeSpacing, true},
    RenderNumber{"Probe radius", &RenderSettings::probe_radius, RenderSettings::min_probe_radius,
                 RenderSettings::max_probe_radius, RenderParameter::ProbeRadius, true},
    RenderNumber{"Probe strength", &RenderSettings::probe_strength, RenderSettings::min_probe_strength,
                 RenderSettings::max_probe_strength, RenderParameter::ProbeStrength}
};

float number_from(std::wstring_view text, float magnitude_limit = 10'000) {
    auto value = utf8(text);
    const auto start = value.find_first_not_of(" \t");
    const auto end = value.find_last_not_of(" \t");
    if (start == std::string::npos) {
        throw std::runtime_error("Enter a number for this field.");
    }
    const char *first = value.data() + start;
    const char *last = value.data() + end + 1;
    if (*first == '+') {
        ++first;
    }
    float result;
    const auto [parsed, error] = std::from_chars(first, last, result);
    if (error != std::errc{} || parsed != last || !std::isfinite(result)) {
        throw std::runtime_error("Enter a finite number for this field.");
    }
    if (std::abs(result) > magnitude_limit) {
        throw std::runtime_error(std::format("Enter a number between {} and {}.", -magnitude_limit, magnitude_limit));
    }
    return result;
}

float &axis(XMFLOAT3 &vector, unsigned component) {
    switch (component) {
        case 0: return vector.x;
        case 1: return vector.y;
        default: return vector.z;
    }
}

float *light_value(SceneDocument &document, SceneObject *object, unsigned field) {
    const unsigned color_start = static_cast<unsigned>(Field::LightRed);
    const unsigned color_end = static_cast<unsigned>(Field::LightBlue);
    if (field >= color_start && field <= color_end) {
        return &axis(object ? object->light.color : document.directional_color, field - color_start);
    }
    if (static_cast<Field>(field) == Field::LightIntensity) {
        return object ? &object->light.intensity : &document.directional_intensity;
    }
    if (!object) {
        return nullptr;
    }
    if (static_cast<Field>(field) == Field::LightRange) {
        return &object->light.range;
    }
    if (object->shape != Shape::SpotLight) {
        return nullptr;
    }
    const unsigned direction_start = static_cast<unsigned>(Field::LightDirectionX);
    const unsigned direction_end = static_cast<unsigned>(Field::LightDirectionZ);
    if (field >= direction_start && field <= direction_end) {
        return &axis(object->light.direction, field - direction_start);
    }
    switch (static_cast<Field>(field)) {
        case Field::SpotInner: return &object->light.inner_degrees;
        case Field::SpotOuter: return &object->light.outer_degrees;
        default: return nullptr;
    }
}

class Editor {
public:
    Editor(const std::filesystem::path &assets, const std::filesystem::path &scene, bool warp, bool validation,
           bool ambient_occlusion)
        : assets_(assets), window_(nullptr), workspace_(window_), automation_(window_.handle()), graphics_(window_.handle(), warp, validation),
          utilization_(warp ? std::nullopt : std::optional{graphics_.native().GetAdapterLuid()}),
          renderer_(graphics_, assets_), compositor_(graphics_, assets_), no_ao_override_(!ambient_occlusion) {
        window_.set_handler([this](UINT message, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
            if (message == WM_GETOBJECT) {
                if (const auto result = automation_.object(wparam, lparam, workspace_.semantic_tree())) return result;
            }
            if (message == platform::UiAutomation::action_message) {
                automation_.perform_pending(workspace_.semantic_tree());
                return 0;
            }
            if (message == WM_CLOSE) {
                window_events_.push_back({Action::Close});
                return 0;
            }
            if (message == WM_COMMAND && HIWORD(wparam) == 1) {
                const auto action = static_cast<Action>(LOWORD(wparam));
                const auto *focus = workspace_.semantic_tree().focused();
                if (focus && focus->role == ui::Role::TextField && (action == Action::Undo || action == Action::Redo)) {
                    ui::InputEvent edit_key{ui::InputType::KeyDown, {}};
                    edit_key.key = action == Action::Undo ? 'Z' : 'Y';
                    edit_key.control = true;
                    workspace_.input(edit_key);
                } else {
                    window_events_.push_back({action});
                }
                return 0;
            }
            return std::nullopt;
        });
        auto shortcuts = editor_accelerators();
        window_.set_shortcuts(shortcuts);
        window_.set_ui_input([this](const ui::InputEvent &event) {
            const bool handled = workspace_.input(event);
            window_.set_ui_capture(workspace_.input_captured());
            return handled;
        }, [this](POINT point) { return workspace_.viewport_interactive(dip_point(point)); },
        [this] { return workspace_.text_caret(); });
        window_.use_client_caption([this](POINT point) {
            const auto position = dip_point(point);
            return workspace_.caption_interactive(position);
        }, [this](POINT point) { return workspace_.caption_maximize(dip_point(point)); });
        std::wstring preference_issue;
        try {
            preferences_path_ = editor_preferences_path();
            preferences_ = load_or_migrate_editor_preferences();
        } catch (const std::exception &error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not read editor preferences: {}", error.what());
            preference_issue = L"Using default editor settings. " + wide(error.what());
        }
        workspace_.restore_layout(preferences_.workspace);
        graphics_.set_vsync(preferences_.vsync);
        if (scene.empty() || scene::is_project(scene)) {
            open(scene.empty() ? lab_path() : scene);
        } else {
            project_ = scene::read_project(lab_path());
            project_path_ = lab_path();
            workspace_.set_assets(project_);
            open(scene);
        }
        if (!preference_issue.empty()) {
            workspace_.set_status(std::move(preference_issue));
        }
    }

    void run(const std::filesystem::path &script_path) {
        std::optional<UiScript> script;
        if (!script_path.empty()) {
            script.emplace(script_path);
            compositor_.enable_profiling();
        }
        UiScriptState script_state;
        window_.show(!script);
        using Clock = platform::MessageTimer::Clock;
        platform::MessageTimer frame_timer;
        auto previous_tick = Clock::now();
        Clock::time_point last_frame{};
        Clock::time_point next_frame{};
        Clock::time_point next_load_update{};
        HANDLE ready_frame_event = nullptr;
        unsigned frame_limit = 0;
        double displayed_frame_seconds = 0;
        while (!closed_ && window_.poll()) {
            const auto tick = Clock::now();
            workspace_.poll();
            present_dirty_ = thumbnails_.poll() || present_dirty_;
            if (tick >= next_load_update) {
                workspace_.set_system_load(utilization_.latest());
                next_load_update = tick + std::chrono::seconds(1);
            }
            const float elapsed = std::min(0.05f, std::chrono::duration<float>(tick - previous_tick).count());
            previous_tick = tick;
            for (auto callbacks = std::exchange(ui_callbacks_, {}); auto &callback : callbacks) {
                try {
                    callback();
                } catch (const std::exception &error) {
                    core::log_format(core::LogLevel::Warning, "editor", "Editor dialog action failed: {}", error.what());
                    workspace_.set_status(wide(error.what()));
                }
            }
            const auto take_events = [&] {
                auto events = std::exchange(window_events_, {});
                auto widgets = workspace_.take_events();
                std::ranges::move(widgets, std::back_inserter(events));
                return events;
            };
            for (auto events = take_events(); !events.empty() && !closed_; events = take_events()) {
                for (const auto &event : events) {
                    try {
                        dispatch(event);
                        if (closed_) {
                            break;
                        }
                    } catch (const std::exception &error) {
                        core::log_format(core::LogLevel::Warning, "editor", "Editor action {} failed: {}",
                                         static_cast<unsigned>(event.action), error.what());
                        workspace_.set_status(wide(error.what()));
                    }
                }
            }
            if (closed_) {
                break;
            }
            if (script && script->done()) break;
            finish_asset_operation();
            handle_keys();
            const auto client = window_.client_size();
            const float dpi = window_.dpi_scale();
            workspace_.resize(client.cx / dpi, client.cy / dpi);
            const auto viewport_bounds = workspace_.viewport_rect();
            window_.set_scene_region({std::lround(viewport_bounds.x * dpi), std::lround(viewport_bounds.y * dpi),
                                      std::lround(viewport_bounds.right() * dpi), std::lround(viewport_bounds.bottom() * dpi)});
            const SIZE size = window_.viewport_size();
            for (const auto &event : window_.take_pointer_events()) {
                handle_pointer(event, size);
            }
            const bool moving_camera = update_camera(elapsed);
            const bool window_dirty = window_.take_redraw();
            present_dirty_ = workspace_.consume_present_dirty() || window_dirty || present_dirty_;
            if (present_dirty_ && automation_.requested()) automation_.publish(workspace_.semantic_tree());
            auto script_delay = std::chrono::milliseconds(0);
            if (script) {
                script_state.path_samples = renderer_.path_samples();
                script_state.workspace = workspace_.profile();
                script_state.text = ui::text_layout_stats();
                script_state.composition = compositor_.stats();
                if (script->step(workspace_.semantic_tree(), script_state, tick)) {
                    // Apply widget actions through the normal editor event loop before
                    // the script observes the resulting semantic tree.
                    continue;
                }
                script_delay = script->delay_remaining(tick);
                if (script_delay.count() == 0 && script->waiting_for_frame(script_state.presented)) present_dirty_ = true;
            }
            if (moving_camera || size.cx != scene_extent_.cx || size.cy != scene_extent_.cy) {
                scene_dirty_ = scene_dirty_ | ui::Dirty::View;
            }
            const bool scene_visible = size.cx > 0 && size.cy > 0;
            const bool reference_pending = frame_.output == Output::PathReference &&
                                           renderer_.path_samples() < frame_.reference_samples &&
                                           renderer_.frame_plan().available();
            const bool temporal_pending = frame_.output == Output::Lighting && frame_.temporal_antialiasing &&
                                          renderer_.temporal_pending();
            const bool preview_ready = renderer_.preview_texture().resource != nullptr;
            const bool has_scene_change = scene_dirty_ != ui::Dirty::None;
            const bool live_scene = frame_.output != Output::PathReference && preferences_.realtime_viewport;
            const bool can_record_scene = graphics_.submission_complete(scene_submission_);
            bool render_scene = scene_visible && can_record_scene && (!preview_ready ||
                (has_scene_change && (moving_camera || scene_waits_for_ui_)) ||
                (!present_dirty_ && (has_scene_change || reference_pending ||
                                                                            temporal_pending || live_scene)));
            const bool refresh_overlay = overlay_dirty_ && preview_ready && !has_scene_change;
            if (client.cx <= 0 || client.cy <= 0 || (!present_dirty_ && !render_scene && !refresh_overlay)) {
                const bool waiting_for_scene = scene_visible && !can_record_scene &&
                                               (has_scene_change || reference_pending || temporal_pending || live_scene);
                if (!waiting_for_scene) {
                    last_frame = {};
                    next_frame = {};
                    displayed_frame_seconds = 0;
                }
                DWORD delay = waiting_for_scene ? 4 : (pending_asset_ || thumbnails_.pending()) ? 32 : 1000;
                if (script_delay.count() > 0) delay = std::min(delay, static_cast<DWORD>(script_delay.count()));
                window_.wait_for_events(delay);
                continue;
            }
            if (!graphics_.try_resize_swap_chain(static_cast<unsigned>(client.cx), static_cast<unsigned>(client.cy))) {
                window_.wait_for_events(8);
                continue;
            }
            if (frame_limit != preferences_.frame_limit) {
                frame_limit = preferences_.frame_limit;
                next_frame = {};
            }
            const auto frame_start = Clock::now();
            if (render_scene && preview_ready && frame_start < next_frame) {
                if (present_dirty_ || refresh_overlay) {
                    // A viewport limit schedules scene work. The workspace keeps
                    // composing in response to input while the scene is paced.
                    render_scene = false;
                } else {
                    auto deadline = moving_camera || pending_asset_ || thumbnails_.pending()
                                      ? std::min(next_frame, frame_start + std::chrono::milliseconds(16)) : next_frame;
                    if (script_delay.count() > 0) deadline = std::min(deadline, tick + script_delay);
                    frame_timer.wait_until(deadline);
                    continue;
                }
            }
            if (const auto event = graphics_.frame_ready_event(); event && event != ready_frame_event) {
                const auto result = platform::wait_for_messages_or_event(
                    event, moving_camera || pending_asset_ || thumbnails_.pending() ? 16 : INFINITE);
                if (result != WAIT_FAILED) {
                    if (result == WAIT_OBJECT_0) {
                        ready_frame_event = event;
                    }
                    // Poll and apply input again after the presentation queue makes room.
                    continue;
                }
            }
            if (render_scene) {
                renderer_.resize(static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
            }
            auto *commands = graphics_.try_begin_frame();
            if (!commands) {
                window_.wait_for_events(4);
                continue;
            }
            if (render_scene && frame_limit != 0) {
                const auto period = std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1.0 / frame_limit));
                // Keep the cadence through small wake-up delays, but never catch up missed frames.
                next_frame = next_frame != Clock::time_point{} && frame_start - next_frame < period
                             ? next_frame + period : frame_start + period;
            }
            if (render_scene && last_frame != Clock::time_point{}) {
                const auto since_last = std::chrono::duration<double>(frame_start - last_frame).count();
                if (since_last > 0.0) {
                    displayed_frame_seconds = displayed_frame_seconds > 0.0
                                              ? std::lerp(displayed_frame_seconds, since_last, 0.15) : since_last;
                }
            }
            if (render_scene) last_frame = frame_start;
            if (render_scene || refresh_overlay) {
                const XMFLOAT2 viewport{static_cast<float>(size.cx), static_cast<float>(size.cy)};
                overlay_.clear();
                if (frame_.output != Output::ShadowMap) {
                    draw_view_orientation(camera_, viewport, overlay_);
                }
                if (const auto gizmo = viewport_gizmo(viewport)) {
                    const auto axis = move_ ? std::get_if<TranslateConstraint>(&move_->constraint) : nullptr;
                    draw_translate_gizmo(*gizmo, viewport, axis ? std::optional{axis->axis} : std::nullopt, overlay_);
                }
                const auto *selection = selection_bounds_ ? &*selection_bounds_ : nullptr;
                if (render_scene) {
                    renderer_.record(camera_, frame_, selection, overlay_);
                    scene_extent_ = size;
                    scene_dirty_ = ui::Dirty::None;
                    const float displayed_fps = preferences_.realtime_viewport && displayed_frame_seconds > 0.0
                                               ? static_cast<float>(1.0 / displayed_frame_seconds) : 0.0f;
                    workspace_.set_timings(renderer_.timings(), renderer_.frame_plan(), renderer_.path_samples(), displayed_fps);
                } else {
                    renderer_.record_preview_overlay(selection, overlay_);
                }
                overlay_dirty_ = false;
            }
            const auto preview = renderer_.preview_texture();
            std::vector<ui::ImageBinding> images{{Workspace::viewport_texture, preview.resource, PreviewTexture::format}};
            const auto &draw = workspace_.draw_list();
            if (const auto index = selection_index(); index >= 0) {
                const auto &entity = current_.document.objects[index];
                constexpr auto material_mask = 1ull << 62;
                for (const auto &item : draw.commands()) {
                    if (item.type != ui::DrawType::Image || (item.texture >> 62) != 1) continue;
                    const auto property = static_cast<scene::MaterialProperty>(item.texture - material_mask);
                    const auto &binding = scene::material_texture(entity, property);
                    if (binding.image) {
                        if (const auto *texture = renderer_.sampled_image(*binding.image)) {
                            images.push_back({item.texture, texture->resource.Get(), texture->srv_format});
                        }
                    }
                }
            }
            thumbnails_.append(graphics_, *commands, draw, project_.assets, images);
            const auto destination = graphics_.begin_back_buffer();
            compositor_.record(*commands, destination, static_cast<unsigned>(client.cx), static_cast<unsigned>(client.cy),
                               dpi, draw, images);
            graphics_.end_back_buffer();
            graphics_.submit(true, false);
            if (render_scene) scene_submission_ = graphics_.last_submission();
            scene_waits_for_ui_ = !render_scene && has_scene_change;
            ++script_state.presented;
            if (render_scene) ++script_state.scene_frames;
            ready_frame_event = nullptr;
            workspace_.consume_present_dirty();
            present_dirty_ = false;
        }
        graphics_.wait_idle();
    }

private:
    ui::Point dip_point(POINT point) const {
        const auto dpi = window_.dpi_scale();
        return {point.x / dpi, point.y / dpi};
    }
    std::filesystem::path lab_path() const {
        return assets_ / L"lab.tajsproject";
    }

    bool bundled(const std::filesystem::path &path) const {
        std::error_code error;
        return std::filesystem::equivalent(path.parent_path(), assets_, error);
    }

    std::filesystem::path scene_destination(const std::filesystem::path &path) const {
        return bundled(path) || scene::is_gltf(path) ? std::filesystem::path{} : path;
    }

    void open(const std::filesystem::path &source) {
        const auto path = std::filesystem::absolute(source).lexically_normal();
        if (scene::is_project(path)) {
            auto project = scene::read_project(path);
            const auto &startup = project.startup_scene;
            auto document = scene::read_scene(startup);
            establish(std::move(document), startup.stem().wstring(), scene_destination(startup), startup);
            project_ = std::move(project);
            thumbnails_.clear();
            project_path_ = path;
            project_assets_dirty_ = false;
            workspace_.set_assets(project_);
            workspace_.set_status(L"Opened project " + project_name());
            sync_view();
            return;
        }
        auto document = scene::read_scene(path);
        establish(std::move(document), path.stem().wstring(), scene_destination(path), path);
    }

    void establish(SceneDocument document, std::wstring name, std::filesystem::path destination,
                   std::filesystem::path source) {
        const auto frame = effective_frame(document);
        renderer_.set_scene(document, renderer::frame_needs_ray_scene(frame));
        renderer_.reset_surface_history();
        scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
        hidden_objects_.clear();
        viewport_scene_ = {};
        frame_ = frame;
        current_ = {std::move(document), {}, next_revision_++};
        undo_.clear();
        redo_.clear();
        move_.reset();
        saved_revision_ = current_.revision;
        ++scene_session_;
        name_ = std::move(name);
        path_ = std::move(destination);
        active_scene_ = std::move(source);
        camera_ = bookmark_ = current_.document.camera;
        workspace_.set_status({});
        sync_document();
        workspace_.set_scene_session(scene_session_);
    }

    bool dirty() const {
        return current_.revision != saved_revision_ || (move_ && move_->changed);
    }

    using Continuation = std::function<void()>;

    void confirm_leave(std::wstring message, std::function<bool()> save_action, Continuation proceed) {
        transition_prompt_ = true;
        workspace_.show_prompt(L"Unsaved changes", std::move(message),
            [this, save_action = std::move(save_action), proceed = std::move(proceed)](unsigned answer) mutable {
                ui_callbacks_.emplace_back([this, answer, save_action = std::move(save_action),
                                            proceed = std::move(proceed)]() mutable {
                    transition_prompt_ = false;
                    if (answer == 1 || (answer == 0 && save_action())) proceed();
                });
            });
    }

    void finish_before_leaving(Continuation proceed) {
        finish_move(false);
        if (!dirty()) {
            proceed();
            return;
        }
        confirm_leave(L"Save changes to \u201C" + name_ + L"\u201D before leaving?",
                      [this] { return save(false); }, std::move(proceed));
    }

    bool save(bool use_picker) {
        finish_move(false);
        auto destination = path_;
        if (use_picker || destination.empty()) {
            destination = window_.select_scene_destination(name_ + L".scene");
        }
        if (destination.empty()) {
            return false;
        }
        if (bundled(destination)) {
            throw std::runtime_error("Save a copy of bundled scenes outside the installed assets folder.");
        }
        scene::save_scene_file(destination, current_.document);
        path_ = std::filesystem::absolute(destination).lexically_normal();
        active_scene_ = path_;
        if (std::ranges::find(project_.scenes, path_) == project_.scenes.end()) {
            project_.scenes.push_back(path_);
        }
        name_ = path_.stem().wstring();
        saved_revision_ = current_.revision;
        workspace_.set_status(L"Saved " + path_.filename().wstring());
        sync_view();
        return true;
    }

    enum class ProjectSave { SaveAs, Catalog };

    void finish_before_project_change(Continuation proceed) {
        finish_before_leaving([this, proceed = std::move(proceed)]() mutable {
            if (project_assets_dirty_) {
                confirm_leave(L"Save changes to the project asset catalog before leaving?",
                              [this] { return save_project(ProjectSave::Catalog); }, std::move(proceed));
            } else {
                proceed();
            }
        });
    }

    bool save_project(ProjectSave mode = ProjectSave::SaveAs) {
        const bool choose_destination = mode == ProjectSave::SaveAs;
        const auto filename = project_path_.empty() ? L"Project.tajsproject" : project_path_.filename().wstring();
        const auto destination = choose_destination || project_path_.empty() || bundled(project_path_)
            ? window_.select_project_destination(filename) : project_path_;
        if (destination.empty()) {
            return false;
        }
        if (!scene::is_project(destination)) {
            throw std::runtime_error("Save projects with a .tajsproject extension.");
        }
        if (bundled(destination)) {
            throw std::runtime_error("Save a copy of the project outside the installed assets folder.");
        }
        if (choose_destination && (active_scene_.empty() || dirty()) && !save(false)) {
            return false;
        }
        auto project = project_;
        if (choose_destination || project.name.empty()) {
            project.name = utf8(destination.stem().wstring());
        }
        if (choose_destination) {
            project.startup_scene = active_scene_;
            if (std::ranges::find(project.scenes, active_scene_) == project.scenes.end()) {
                project.scenes.push_back(active_scene_);
            }
        }
        scene::save_project_file(destination, project);
        project_ = std::move(project);
        project_path_ = std::filesystem::absolute(destination).lexically_normal();
        project_assets_dirty_ = false;
        workspace_.set_status(L"Saved " + destination.filename().wstring());
        sync_view();
        return true;
    }

    void begin_asset_operation(AssetOperation operation, const std::filesystem::path &source) {
        if (source.empty() || pending_asset_) {
            return;
        }
        auto path = scene::canonical_asset_source(source);
        auto task = std::async(std::launch::async, [operation, path] {
            if (operation == AssetOperation::Reimport) {
                return LoadedAsset(assets::load_gltf(path));
            }
            return LoadedAsset(scene::read_scene(path));
        });
        pending_asset_ = PendingAsset{operation, path, scene_session_, std::move(task)};
        workspace_.set_assets_busy(true);
        workspace_.set_status((operation == AssetOperation::Reimport ? L"Reimporting " : L"Importing ") +
                              path.filename().wstring() + L"...");
    }

    void finish_asset_operation() {
        if (!pending_asset_ || pending_asset_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        auto pending = std::move(*pending_asset_);
        pending_asset_.reset();
        workspace_.set_assets_busy(false);
        if (pending.scene_session != scene_session_) {
            return;
        }
        try {
            auto loaded = pending.result.get();
            finish_move(false);
            auto document = current_.document;
            if (pending.operation == AssetOperation::Reimport) {
                const auto updated = scene::reimport_mesh_asset(document, pending.path, std::get<assets::GltfAsset>(loaded));
                if (updated != 0) {
                    change(std::move(document), current_.selection);
                }
                thumbnails_.invalidate(pending.path);
                workspace_.set_status(updated == 0 ? L"Asset verified. The current scene has no instances."
                                                    : std::format(L"Reimported {} mesh instances.", updated));
                return;
            }

            auto project = project_;
            const auto asset_id = scene::register_project_asset(project, pending.path);
            auto &instances = std::get<SceneDocument>(loaded).objects;
            document.objects.reserve(document.objects.size() + instances.size());
            Selection selection;
            for (auto &object : instances) {
                object.id = scene::allocate_entity_id(document);
                if (!selection.id) {
                    selection.id = object.id;
                }
                document.objects.push_back(std::move(object));
            }
            change(std::move(document), selection);
            project_assets_dirty_ |= project.assets.size() != project_.assets.size();
            project_ = std::move(project);
            workspace_.set_assets(project_, asset_id);
            workspace_.set_status(std::format(L"Added {} mesh instances.", instances.size()));
        } catch (const std::exception &error) {
            workspace_.set_status(wide(error.what()));
        }
    }

    std::wstring project_name() const {
        return project_.name.empty() ? project_path_.stem().wstring() : wide(project_.name);
    }

    void sync_view() {
        workspace_.set_view(name_, project_name(), dirty(), move_tool_, !undo_.empty(), !redo_.empty(), frame_, preferences_,
                            current_.document);
        workspace_.set_project_scene_tabs(project_, active_scene_);
    }

    void sync_camera_clip() {
        const auto &authored_camera = current_.document.camera;
        for (auto *camera : {&camera_, &bookmark_}) {
            camera->near_distance_m = authored_camera.near_distance_m;
            camera->far_distance_m = authored_camera.far_distance_m;
        }
    }

    FrameOptions effective_frame(const SceneDocument &document) const {
        auto frame = frame_options(document.render_settings);
        frame.output = frame_.output;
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
        } catch (const std::exception &error) {
            core::log_format(core::LogLevel::Warning, "editor", "Could not save editor preferences: {}", error.what());
            workspace_.set_status(L"Applied for this session. " + wide(error.what()));
        }
    }

    void sync_document() {
        sync_outliner();
        sync_inspector();
        sync_view();
    }

    void sync_outliner() {
        workspace_.set_scene(current_.document, viewport_scene_.hidden, viewport_scene_.sun_hidden);
    }

    void publish_scene(const SceneDocument &document, bool ray_scene) {
        auto staged = viewport_scene(document, hidden_objects_, viewport_scene_.sun_hidden);
        renderer_.set_scene(staged.document(document), ray_scene);
        viewport_scene_ = std::move(staged);
        scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
    }

    void change_viewport_visibility(std::unordered_set<scene::EntityId> hidden, bool sun_hidden) {
        auto staged = viewport_scene(current_.document, hidden, sun_hidden);
        renderer_.set_scene(staged.document(current_.document), renderer::frame_needs_ray_scene(frame_));
        hidden_objects_ = std::move(hidden);
        viewport_scene_ = std::move(staged);
        renderer_.reset_surface_history();
        sync_outliner();
        sync_outline(selection_index());
        scene_dirty_ = scene_dirty_ | ui::Dirty::View;
    }

    void toggle_object_visibility(int index) {
        if (index == light_selection) {
            change_viewport_visibility(hidden_objects_, !viewport_scene_.sun_hidden);
        } else if (index >= 0 && static_cast<std::size_t>(index) < current_.document.objects.size()) {
            auto hidden = hidden_objects_;
            const auto id = current_.document.objects[index].id;
            if (!hidden.erase(id)) {
                if (viewport_scene_.is_hidden(index)) {
                    workspace_.set_status(L"Show the parent to reveal this object.");
                    return;
                }
                hidden.insert(id);
            }
            change_viewport_visibility(std::move(hidden), viewport_scene_.sun_hidden);
        }
    }

    int selection_index() const {
        return selection_index(current_.selection);
    }

    int selection_index(Selection selection) const {
        if (selection.directional_light) {
            return light_selection;
        }
        if (selection.id == 0) {
            return no_selection;
        }
        const auto &objects = current_.document.objects;
        const auto selected = std::ranges::find(objects, selection.id, &SceneObject::id);
        return selected == objects.end() ? no_selection : static_cast<int>(selected - objects.begin());
    }

    void sync_inspector() {
        const int index = selection_index();
        sync_outline(index);
        workspace_.set_inspector(current_.document, index);
    }

    void sync_outline(int index) {
        selection_bounds_.reset();
        selection_world_.reset();
        if (index >= 0 && !viewport_scene_.is_hidden(index)) {
            const scene::SceneTransforms transforms(current_.document);
            const auto world = transforms.world(index);
            selection_bounds_ = scene::object_bounds(current_.document.objects[index], world);
            XMStoreFloat4x4(&selection_world_.emplace(), world);
        }
    }

    std::optional<TranslateGizmo> viewport_gizmo(XMFLOAT2 viewport) const {
        if (!move_tool_ || !selection_world_ || frame_.output == Output::ShadowMap) {
            return std::nullopt;
        }
        return make_translate_gizmo(camera_, XMLoadFloat4x4(&*selection_world_), viewport, local_translate_);
    }

    void frame_selection() {
        if (!selection_bounds_) {
            return;
        }
        const auto size = window_.viewport_size();
        if (size.cx <= 0 || size.cy <= 0) {
            return;
        }
        const auto min = XMLoadFloat3(&selection_bounds_->min);
        const auto max = XMLoadFloat3(&selection_bounds_->max);
        const auto center = (max + min) * 0.5f;
        const float radius = std::max(0.15f, XMVectorGetX(XMVector3Length(max - min)) * 0.5f);
        const auto projection = camera_.projection(static_cast<float>(size.cx) / static_cast<float>(size.cy));
        const float scale = std::max(XMVectorGetX(projection.r[0]), XMVectorGetY(projection.r[1]));
        const float distance = radius * std::sqrt(1 + scale * scale) * 1.1f + camera_.near_distance_m;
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

    std::uint64_t record_edit(Edit previous, Selection after) {
        undo_.push_back({std::move(previous), after});
        if (undo_.size() > 64) {
            undo_.pop_front();
        }
        redo_.clear();
        return next_revision_++;
    }

    void change(SceneDocument document, Selection selection, bool update_geometry = true) {
        const auto frame = effective_frame(document);
        const bool ray_scene = renderer::frame_needs_ray_scene(frame);
        if (update_geometry || document.environment != current_.document.environment ||
            (ray_scene && !renderer::frame_needs_ray_scene(frame_))) {
            publish_scene(document, ray_scene);
        }
        const auto revision = record_edit(std::move(current_), selection);
        current_ = {std::move(document), selection, revision};
        frame_ = frame;
        scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
        sync_camera_clip();
        workspace_.set_status({});
        if (update_geometry) {
            sync_document();
        } else {
            sync_view();
        }
    }

    void restore(std::deque<HistoryEntry> &from, std::deque<HistoryEntry> &to) {
        finish_move(false);
        if (from.empty()) {
            return;
        }
        auto &entry = from.back();
        const auto frame = effective_frame(entry.snapshot.document);
        publish_scene(entry.snapshot.document, renderer::frame_needs_ray_scene(frame));
        const auto next_entity_id = std::max(current_.document.next_entity_id, entry.snapshot.document.next_entity_id);
        to.push_back({std::move(current_), entry.snapshot.selection});
        to.back().snapshot.selection = entry.return_selection;
        current_ = std::move(entry.snapshot);
        from.pop_back();
        current_.document.next_entity_id = next_entity_id;
        frame_ = frame;
        sync_camera_clip();
        workspace_.set_status({});
        sync_document();
    }

    void change_render_settings(RenderSettings settings) {
        if (current_.document.render_settings == settings) {
            frame_ = effective_frame(current_.document);
            scene_dirty_ = scene_dirty_ | ui::Dirty::View;
            sync_view();
            return;
        }
        auto document = current_.document;
        document.render_settings = settings;
        try {
            change(std::move(document), current_.selection, false);
        } catch (...) {
            sync_view();
            throw;
        }
    }

    void change_render_number(const RenderNumber &number, const std::wstring &value) {
        auto settings = current_.document.render_settings;
        if (displayed_value(settings.*number.field, number.distance) == value) {
            return;
        }
        try {
            const float parsed = number.distance ? scene::parse_distance_meters(utf8(value)) : number_from(value);
            if (parsed < number.minimum || parsed > number.maximum) {
                throw std::runtime_error(std::format("{} must be between {} and {}{}.",
                                                     number.name, number.minimum, number.maximum,
                                                     number.distance ? " m" : ""));
            }
            settings.*number.field = parsed;
        } catch (...) {
            sync_view();
            throw;
        }
        change_render_settings(settings);
    }

    void change_camera_clip(RenderParameter field, const std::wstring &value) {
        auto document = current_.document;
        auto &distance = field == RenderParameter::CameraNear ? document.camera.near_distance_m : document.camera.far_distance_m;
        if (displayed_value(distance, true) == value) {
            return;
        }
        try {
            const auto meters = scene::parse_distance_meters(utf8(value));
            if (distance == meters) {
                sync_view();
                return;
            }
            distance = meters;
            scene::validate_camera_clip(document.camera);
            change(std::move(document), current_.selection, false);
        } catch (...) {
            sync_view();
            throw;
        }
    }

    void change_environment(scene::Environment environment) {
        scene::validate_environment(environment);
        if (environment == current_.document.environment) {
            return;
        }
        auto document = current_.document;
        document.environment = std::move(environment);
        change(std::move(document), current_.selection, false);
    }

    void change_environment_number(RenderParameter field, const std::wstring &value) {
        auto environment = current_.document.environment;
        if (environment.source.empty()) {
            return;
        }
        auto &component = field == RenderParameter::EnvironmentStrength ? environment.strength : environment.yaw_degrees;
        if (displayed_value(component) == value) {
            return;
        }
        try {
            component = number_from(value, std::numeric_limits<float>::max());
            change_environment(std::move(environment));
        } catch (...) {
            sync_view();
            throw;
        }
    }

    void change_reference_number(RenderParameter field, const std::wstring &value) {
        auto settings = current_.document.render_settings;
        const bool samples = field == RenderParameter::ReferenceSamples;
        auto &count = samples ? settings.reference_samples : settings.reference_bounces;
        const auto limit = samples ? RenderSettings::max_reference_samples : RenderSettings::max_reference_bounces;
        if (displayed_value(static_cast<float>(count)) == value) {
            return;
        }
        try {
            const float parsed = number_from(value);
            if (parsed < 1.0f || parsed > static_cast<float>(limit) || std::trunc(parsed) != parsed) {
                throw std::runtime_error(std::format("Enter an integer between 1 and {}.", limit));
            }
            count = static_cast<unsigned>(parsed);
            change_render_settings(settings);
        } catch (...) {
            sync_view();
            throw;
        }
    }

    void change_field(unsigned field, const std::wstring &value) {
        const int selection = selection_index();
        if (selection == no_selection) {
            return;
        }
        auto document = current_.document;
        auto *object = selection >= 0 ? &document.objects[selection] : nullptr;
        if (field == static_cast<unsigned>(Field::Name) && object) {
            if (scene::set_entity_name(document, object->id, utf8(value))) {
                change(std::move(document), current_.selection);
            }
            return;
        }
        const unsigned first_axis = static_cast<unsigned>(Field::X);
        const unsigned first_size = static_cast<unsigned>(Field::Width);
        const unsigned roughness = static_cast<unsigned>(Field::Roughness);
        const unsigned first_light_value = static_cast<unsigned>(Field::LightRed);
        const unsigned last_light_value = static_cast<unsigned>(Field::SpotOuter);
        if (field == roughness || field == static_cast<unsigned>(Field::Metallic)) {
            if (object && scene::has_geometry(object->shape)) {
                const auto property = field == roughness ? scene::MaterialProperty::Roughness : scene::MaterialProperty::Metallic;
                if (set_material_value(document, *object, property, 0, value)) {
                    change(std::move(document), current_.selection);
                }
            }
            return;
        }
        if (field < first_axis || field > last_light_value) {
            return;
        }
        if (object && field < first_size) {
            if (scene::set_local_position_component(document, object->id, field - first_axis, utf8(value))) {
                change(std::move(document), current_.selection);
            } else {
                sync_inspector();
            }
            return;
        }
        const bool local_light = object && scene::is_local_light(object->shape);
        const bool light_field = field >= first_light_value;
        const bool dimension = field >= first_size && field < roughness;
        const bool distance = object && (field == static_cast<unsigned>(Field::LightRange) ||
                                          (dimension && object->shape != Shape::Mesh));
        float *component = nullptr;
        if (light_field) {
            if (local_light || selection == light_selection) {
                component = light_value(document, object, field);
            }
        } else if (dimension && object && !local_light) {
            component = &axis(object->size, field - first_size);
        } else if (field < first_size) {
            component = &axis(document.direction_to_light, field - first_axis);
        }
        if (!component || displayed_value(*component, distance) == value) {
            return;
        }
        const float updated = distance ? scene::parse_distance_meters(utf8(value)) :
                              number_from(value, light_field ? std::numeric_limits<float>::max() : 10'000);
        if (dimension && updated <= 0) {
            throw std::runtime_error("Dimensions and scale must be greater than zero.");
        }
        if (*component == updated) {
            sync_inspector();
            return;
        }
        *component = updated;
        if (selection == light_selection) {
            scene::validate_directional_light(document);
        } else if (local_light) {
            scene::validate_local_light(object->shape, object->light);
        }
        change(std::move(document), current_.selection);
    }

    bool set_material_value(SceneDocument &document, const SceneObject &object, scene::MaterialProperty property,
                            unsigned component, const std::wstring &text) const {
        const auto &metadata = scene::material_property_metadata(property);
        const bool distance = metadata.unit == scene::MaterialPropertyUnit::Meters;
        auto value = scene::material_property_value(object, property);
        if (const auto *toggle = std::get_if<bool>(&value)) {
            return scene::set_material_property(document, object.id, property, !*toggle);
        }
        const auto channel = metadata.kind == scene::MaterialPropertyKind::Color
                             ? axis(std::get<XMFLOAT3>(value), component) : std::get<float>(value);
        return displayed_value(channel, distance) != text &&
               scene::set_material_component(document, object.id, property, component, utf8(text));
    }

    void edit_material_property(const Event &event) {
        const auto index = selection_index();
        if (index < 0 || event.entity != current_.selection.id || event.material_property >= scene::material_property_count) {
            return;
        }
        const auto property = static_cast<scene::MaterialProperty>(event.material_property);
        const auto &object = current_.document.objects[index];
        if (!scene::material_property_available(object, property)) {
            return;
        }
        const auto &metadata = scene::material_property_metadata(property);
        const auto widget = static_cast<MaterialWidgetCommand>(event.index);
        if (metadata.kind == scene::MaterialPropertyKind::Texture) {
            edit_material_texture(object, property, widget);
        } else if (metadata.kind == scene::MaterialPropertyKind::Color && widget == MaterialWidgetCommand::PickColor) {
            const auto color = std::get<XMFLOAT3>(scene::material_property_value(object, property));
            workspace_.show_color_picker(color, [this, entity = object.id, session = scene_session_, property](XMFLOAT3 chosen) {
                ui_callbacks_.emplace_back([this, entity, session, property, chosen] {
                    if (session != scene_session_ || entity != current_.selection.id) return;
                    auto document = current_.document;
                    if (scene::set_material_property(document, entity, property, chosen)) {
                        change(std::move(document), current_.selection);
                    }
                });
            });
        } else {
            auto document = current_.document;
            if (set_material_value(document, object, property, static_cast<unsigned>(event.index), event.value)) {
                change(std::move(document), current_.selection);
            } else {
                sync_inspector();
            }
        }
    }

    void reset_material() {
        const auto selected = workspace_.material_reset_menu();
        if (!selected || current_.selection.id == 0) {
            return;
        }
        auto document = current_.document;
        const auto entity = current_.selection.id;
        bool changed = false;
        if (*selected == scene::MaterialProperty::Count) {
            const auto &object = document.objects[selection_index()];
            for (unsigned index = 0; index < scene::material_property_count; ++index) {
                const auto property = static_cast<scene::MaterialProperty>(index);
                if (scene::material_overridden(object, property)) {
                    changed |= scene::reset_material_property(document, entity, property);
                }
            }
        } else {
            changed = scene::reset_material_property(document, entity, *selected);
        }
        if (changed) {
            change(std::move(document), current_.selection);
        }
    }

    void edit_material_texture(const SceneObject &object, scene::MaterialProperty property, MaterialWidgetCommand widget) {
        using enum MaterialWidgetCommand;
        std::filesystem::path source;
        if (widget == ChooseTexture) {
            source = window_.select_material_texture();
            if (source.empty()) {
                return;
            }
        } else if (widget == ClearTexture && !scene::material_texture(object, property).image) {
            return;
        } else if (widget != ClearTexture && widget != ResetTexture) {
            return;
        }
        auto document = current_.document;
        const bool changed = widget == ResetTexture
                             ? scene::reset_material_property(document, object.id, property)
                             : scene::set_material_texture(document, object.id, property, source);
        if (changed) {
            change(std::move(document), current_.selection);
        }
    }

    std::wstring displayed_value(float value, bool distance = false) const {
        return distance ? scene::format_distance_meters(value, preferences_.always_meters) : std::format(L"{:.6g}", value);
    }

    void add(Shape shape) {
        auto document = current_.document;
        SceneObject object;
        object.id = scene::allocate_entity_id(document);
        object.shape = shape;
        if (shape == Shape::Column) {
            object.size = {0.5f, 1.8f, 0.5f};
        }
        XMStoreFloat3(&object.position, XMLoadFloat3(&camera_.position) + camera_.forward() * 5);
        if (!scene::is_local_light(shape)) {
            object.position.y = std::max(shape == Shape::Box ? 0.5f : 0.0f, object.position.y);
        }
        const Selection selection{object.id};
        document.objects.push_back(std::move(object));
        change(std::move(document), selection);
    }

    void remove_selection() {
        const int index = selection_index();
        if (index < 0) {
            return;
        }
        auto document = current_.document;
        scene::remove_entity(document, document.objects[index].id);
        change(std::move(document), {});
    }

    void parent_selection(int parent_index) {
        const int index = selection_index();
        const auto &source = current_.document.objects;
        if (index < 0 || parent_index < -1 || (parent_index >= 0 && static_cast<std::size_t>(parent_index) >= source.size())) {
            return;
        }
        const auto parent = parent_index < 0 ? 0 : source[parent_index].id;
        if (source[index].parent == parent) {
            return;
        }
        auto document = current_.document;
        scene::reparent(document, source[index].id, parent);
        change(std::move(document), current_.selection);
    }

    void capture() {
        const auto index = static_cast<unsigned>(frame_.output);
        const auto shadow_name = techniques[static_cast<unsigned>(frame_.technique)].file_stem;
        const auto path = window_.select_capture(name_ + L"-" + shadow_name + L"-" + outputs[index].file_stem + L".png");
        const SIZE size = window_.viewport_size();
        if (path.empty() || size.cx <= 0 || size.cy <= 0) {
            return;
        }
        const auto width = static_cast<unsigned>(size.cx);
        const auto height = static_cast<unsigned>(size.cy);
        renderer_.resize(width, height);
        renderer_.draw(camera_, frame_);
        platform::write_png(path, width, height, renderer_.capture());
        workspace_.set_status(L"Saved " + path.filename().wstring());
        overlay_dirty_ = true;
    }

    void dispatch(const Event &event) {
        if (transition_prompt_ || (event.scene_session && event.scene_session != scene_session_)) {
            return;
        }
        finish_move(false);
        switch (event.action) {
            case Action::Open: workspace_.show_open_menu(); break;
            case Action::AddMenu: workspace_.show_add_menu(); break;
            case Action::LayoutMenu: workspace_.show_layout_menu(); break;
            case Action::ViewModeMenu: workspace_.show_view_picker(); break;
            case Action::ToggleViewportFocus: workspace_.toggle_viewport_focus(); break;
            case Action::SearchOutliner: workspace_.search_outliner(); break;
            case Action::SaveWorkspaceLayout:
                preferences_.workspace = workspace_.layout_preferences();
                save_preferences();
                break;
            case Action::FrameSelection: frame_selection(); break;
            case Action::ToggleObjectVisibility:
                toggle_object_visibility(event.scene_session
                    ? selection_index({event.entity, event.index == light_selection}) : event.index);
                break;
            case Action::ShowAllObjects: change_viewport_visibility({}, false); break;
            case Action::OpenFile:
                if (auto path = window_.select_scene(); !path.empty()) {
                    const bool project = scene::is_project(path);
                    auto complete = [this, path = std::move(path)] { open(path); };
                    if (project) finish_before_project_change(std::move(complete));
                    else finish_before_leaving(std::move(complete));
                }
                break;
            case Action::NewScene:
                finish_before_leaving([this] {
                    auto document = SceneDocument{};
                    document.camera = current_.document.camera;
                    establish(std::move(document), L"Untitled", {}, {});
                });
                break;
            case Action::OpenLab:
                finish_before_project_change([this] { open(lab_path()); });
                break;
            case Action::ProjectScenes: workspace_.show_project_scenes(project_, active_scene_, event.index != 0); break;
            case Action::ShowOutliner: workspace_.show_asset_browser(false); break;
            case Action::ShowAssets: workspace_.toggle_asset_browser(); break;
            case Action::ToggleOutputLog: workspace_.toggle_output_log(); break;
            case Action::ToggleDiagnostics: workspace_.toggle_diagnostics(); break;
            case Action::ImportAsset:
                if (!pending_asset_) {
                    begin_asset_operation(AssetOperation::Place, window_.select_mesh_asset());
                }
                break;
            case Action::PlaceAsset:
            case Action::ReimportAsset: {
                const auto asset = std::ranges::find(project_.assets, workspace_.selected_asset(), &scene::ProjectAsset::id);
                if (asset != project_.assets.end()) {
                    begin_asset_operation(event.action == Action::PlaceAsset ? AssetOperation::Place : AssetOperation::Reimport,
                                          asset->source);
                }
                break;
            }
            case Action::OpenProjectScene:
                if (event.index >= 0 && static_cast<std::size_t>(event.index) < project_.scenes.size()) {
                    finish_before_leaving([this, path = project_.scenes[event.index]] { open(path); });
                }
                break;
            case Action::CloseProjectSceneTab:
                finish_before_leaving([this, index = event.index, closing = active_scene_] {
                    if (index >= 0 && static_cast<std::size_t>(index) < project_.scenes.size()) {
                        open(project_.scenes[index]);
                    } else {
                        auto document = SceneDocument{};
                        document.camera = current_.document.camera;
                        establish(std::move(document), L"Untitled", {}, {});
                    }
                    workspace_.hide_project_scene_tab(closing);
                });
                break;
            case Action::Save: save(false); break;
            case Action::SaveAs: save(true); break;
            case Action::SaveProject: save_project(); break;
            case Action::Close: finish_before_project_change([this] { closed_ = true; }); break;
            case Action::Undo: restore(undo_, redo_); break;
            case Action::Redo: restore(redo_, undo_); break;
            case Action::SelectTool:
            case Action::MoveTool:
                move_tool_ = event.action == Action::MoveTool;
                workspace_.set_status({});
                sync_view();
                overlay_dirty_ = true;
                window_.focus_scene();
                break;
            case Action::ToggleTransformSpace:
                if (move_tool_) {
                    local_translate_ = !local_translate_;
                    workspace_.set_transform_space(local_translate_);
                    workspace_.set_status(local_translate_ ? L"Move along local axes" : L"Move along world axes");
                    overlay_dirty_ = true;
                    window_.focus_scene();
                }
                break;
            case Action::AddGroup: add(Shape::Group); break;
            case Action::ChooseParent: workspace_.show_parent_menu(current_.document, selection_index()); break;
            case Action::SetParent: parent_selection(event.index); break;
            case Action::AddBox: add(Shape::Box); break;
            case Action::AddColumn: add(Shape::Column); break;
            case Action::AddPointLight: add(Shape::PointLight); break;
            case Action::AddSpotLight: add(Shape::SpotLight); break;
            case Action::DeleteObject: remove_selection(); break;
            case Action::SelectObject:
                if (event.index == light_selection) {
                    select({0, true});
                } else if (selection_index({event.entity}) >= 0) {
                    select({event.entity});
                }
                break;
            case Action::CommitField:
                if (event.entity == current_.selection.id && selection_index() != no_selection) {
                    try {
                        change_field(static_cast<unsigned>(event.index), event.value);
                    } catch (...) {
                        sync_inspector();
                        throw;
                    }
                }
                break;
            case Action::ResetMaterial: reset_material(); break;
            case Action::CommitMaterialProperty:
                try {
                    edit_material_property(event);
                } catch (...) {
                    sync_inspector();
                    throw;
                }
                break;
            case Action::ToggleLightShadows:
                if (const int index = selection_index(); index >= 0 &&
                    scene::is_local_light(current_.document.objects[index].shape)) {
                    auto document = current_.document;
                    auto &light = document.objects[index].light;
                    light.shadows = !light.shadows;
                    change(std::move(document), current_.selection);
                }
                break;
            case Action::UseCamera: {
                auto document = current_.document;
                document.camera = camera_;
                change(std::move(document), current_.selection);
                workspace_.set_status(L"Set the scene's default camera.");
                break;
            }
            case Action::Capture: capture(); break;
            case Action::Inspector: workspace_.show_panel(Workspace::Panel::Inspector); break;
            case Action::Settings: workspace_.show_panel(Workspace::Panel::SceneSettings); break;
            case Action::EditorSettings:
                workspace_.show_preferences(preferences_, [this](EditorPreferences preferences) {
                    ui_callbacks_.emplace_back([this, preferences]() mutable {
                        preferences.workspace = preferences_.workspace;
                        preferences_ = preferences;
                        apply_editor_preferences();
                    });
                });
                break;
            case Action::SetTechnique:
                if (static_cast<unsigned>(event.index) < techniques.size()) {
                    auto settings = current_.document.render_settings;
                    settings.shadow_technique = static_cast<unsigned>(event.index);
                    change_render_settings(settings);
                }
                break;
            case Action::SetOutput:
                if (static_cast<unsigned>(event.index) < outputs.size()) {
                    auto frame = frame_;
                    frame.output = static_cast<Output>(event.index);
                    if (renderer::frame_needs_ray_scene(frame) && !renderer::frame_needs_ray_scene(frame_)) {
                        publish_scene(current_.document, true);
                    }
                    if (frame_.output != frame.output && core::log_enabled(core::LogLevel::Debug)) {
                        core::log_format(core::LogLevel::Debug, "editor", "Viewport view: {}", utf8(outputs[event.index].name));
                    }
                    frame_ = frame;
                    scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                    workspace_.set_status({});
                    sync_view();
                }
                break;
            case Action::ToggleOcclusion: {
                auto settings = current_.document.render_settings;
                settings.ambient_occlusion = !frame_.ambient_occlusion;
                no_ao_override_ = false;
                change_render_settings(settings);
                break;
            }
            case Action::ToggleRayOcclusion: {
                auto settings = current_.document.render_settings;
                settings.ray_ambient_occlusion = !settings.ray_ambient_occlusion;
                change_render_settings(settings);
                break;
            }
            case Action::ToggleDiffuseProbes: {
                auto settings = current_.document.render_settings;
                settings.diffuse_probes = !settings.diffuse_probes;
                change_render_settings(settings);
                break;
            }
            case Action::ToggleReflections: {
                auto settings = current_.document.render_settings;
                settings.screen_reflections = !settings.screen_reflections;
                change_render_settings(settings);
                break;
            }
            case Action::ToggleHybridReflections: {
                auto settings = current_.document.render_settings;
                settings.hybrid_reflections = !settings.hybrid_reflections;
                change_render_settings(settings);
                break;
            }
            case Action::ToggleTemporalAntialiasing: {
                auto settings = current_.document.render_settings;
                settings.temporal_antialiasing = !settings.temporal_antialiasing;
                change_render_settings(settings);
                break;
            }
            case Action::ToggleGpuCulling: {
                auto settings = current_.document.render_settings;
                settings.gpu_frustum_culling = !settings.gpu_frustum_culling;
                change_render_settings(settings);
                break;
            }
            case Action::ChooseEnvironment:
                if (auto source = window_.select_environment(); !source.empty()) {
                    auto environment = current_.document.environment;
                    environment.source = std::filesystem::absolute(source).lexically_normal();
                    change_environment(std::move(environment));
                }
                break;
            case Action::ClearEnvironment:
                change_environment({});
                break;
            case Action::ResetSettings:
                no_ao_override_ = false;
                if (current_.document.environment == scene::Environment{} &&
                    current_.document.camera.near_distance_m == Camera::near_clip &&
                    current_.document.camera.far_distance_m == Camera::far_clip) {
                    change_render_settings({});
                } else {
                    auto document = current_.document;
                    document.render_settings = {};
                    document.environment = {};
                    document.camera.near_distance_m = Camera::near_clip;
                    document.camera.far_distance_m = Camera::far_clip;
                    change(std::move(document), current_.selection, false);
                }
                break;
            case Action::CommitExposure:
                change_render_number(exposure, event.value);
                break;
            case Action::CommitRenderParameter: {
                const auto field = static_cast<RenderParameter>(event.index);
                const auto number = std::ranges::find(render_numbers, field, &RenderNumber::parameter);
                if (number != render_numbers.end()) {
                    change_render_number(*number, event.value);
                } else if (field == RenderParameter::EnvironmentStrength || field == RenderParameter::EnvironmentYaw) {
                    change_environment_number(field, event.value);
                } else if (field == RenderParameter::ReferenceSamples || field == RenderParameter::ReferenceBounces) {
                    change_reference_number(field, event.value);
                } else if (field == RenderParameter::CameraNear || field == RenderParameter::CameraFar) {
                    change_camera_clip(field, event.value);
                }
                break;
            }
            case Action::Bookmark: bookmark_ = camera_; workspace_.set_status(L"Camera bookmarked."); break;
            case Action::RestoreCamera:
            case Action::ResetCamera:
                camera_ = event.action == Action::RestoreCamera ? bookmark_ : current_.document.camera;
                renderer_.reset_surface_history();
                scene_dirty_ = scene_dirty_ | ui::Dirty::View;
                break;
        }
    }

    void handle_keys() {
        for (unsigned index = 0; index < std::min(viewport_outputs.size(), std::size_t{9}); ++index) {
            if (window_.take_key('1' + index)) {
                dispatch({Action::SetOutput, static_cast<int>(viewport_outputs[index])});
            }
        }
        for (const auto &command : viewport_shortcuts()) {
            if (window_.take_key(command.key)) {
                dispatch({command.action, command.action == Action::ToggleObjectVisibility ? selection_index() : 0});
            }
        }
        if (window_.take_key(VK_ESCAPE)) {
            finish_move(true);
        }
    }

    bool update_camera(float seconds) {
        const auto mouse = window_.take_mouse_delta();
        const auto *focus = workspace_.semantic_tree().focused();
        if (focus && focus->role == ui::Role::TextField) return false;
        const float forward = static_cast<float>(window_.down('W') - window_.down('S'));
        const float right = static_cast<float>(window_.down('D') - window_.down('A'));
        const float up = static_cast<float>(window_.down('E') - window_.down('Q'));
        if (move_ || (mouse.x == 0 && mouse.y == 0 && forward == 0 && right == 0 && up == 0)) {
            return false;
        }
        const float speed = preferences_.camera_speed_mps * (seconds * (window_.down(VK_SHIFT) ? 3.0f : 1.0f));
        camera_.turn(static_cast<float>(mouse.x) * 0.0035f, static_cast<float>(-mouse.y) * 0.0035f);
        camera_.move(forward * speed, right * speed, up * speed);
        return true;
    }

    void handle_pointer(platform::PointerEvent event, SIZE size) {
        const XMFLOAT2 pixel{static_cast<float>(event.point.x), static_cast<float>(event.point.y)};
        const XMFLOAT2 viewport{static_cast<float>(size.cx), static_cast<float>(size.cy)};
        if (event.phase == PointerPhase::Cancel) {
            finish_move(true);
        } else if (event.phase == PointerPhase::Press) {
            if (frame_.output == Output::ShadowMap) {
                workspace_.set_status(L"The shadow map uses the light's view. Select objects in the Outliner.");
                return;
            }
            if (const auto gizmo = viewport_gizmo(viewport)) {
                if (const auto axis = begin_axis_drag(*gizmo, camera_, pixel, viewport)) {
                    move_ = Move{current_, current_.selection.id, *axis, gizmo->origin, gizmo->origin};
                    overlay_dirty_ = true;
                    return;
                }
                if (hit_gizmo_center(*gizmo, pixel)) {
                    begin_ground_drag(gizmo->origin, pixel, viewport);
                    return;
                }
            }
            select({pick_object(viewport_scene_.document(current_.document), camera_,
                                pixel.x, pixel.y, viewport.x, viewport.y)});
            if (move_tool_ && selection_world_) {
                const auto &position = *selection_world_;
                begin_ground_drag({position._41, position._42, position._43}, pixel, viewport);
            }
        } else if (move_) {
            if (const auto next = drag_position(*move_, pixel, viewport);
                next && distinct_position(*next, move_->last_position)) {
                update_move(*next);
            }
            if (event.phase == PointerPhase::Release) {
                finish_move(false);
            }
        }
    }

    void begin_ground_drag(XMFLOAT3 origin, XMFLOAT2 pixel, XMFLOAT2 viewport) {
        if (const auto start = ground_point(camera_, pixel.x, pixel.y, viewport.x, viewport.y, origin.y)) {
            move_ = Move{current_, current_.selection.id, *start, origin, origin};
        }
    }

    std::optional<XMFLOAT3> drag_position(const Move &move, XMFLOAT2 pixel, XMFLOAT2 viewport) const {
        if (const auto axis = std::get_if<TranslateConstraint>(&move.constraint)) {
            return translate_on_axis(*axis, move.object_start, camera_, pixel, viewport);
        }
        const auto &start = move.object_start;
        if (const auto point = ground_point(camera_, pixel.x, pixel.y, viewport.x, viewport.y, start.y)) {
            const auto &ground = std::get<XMFLOAT3>(move.constraint);
            return XMFLOAT3{start.x + point->x - ground.x, start.y, start.z + point->z - ground.z};
        }
        return std::nullopt;
    }

    void update_move(XMFLOAT3 next) {
        const int index = selection_index({move_->entity});
        if (index < 0) {
            return;
        }
        try {
            const auto &start = move_->object_start;
            const bool changed = distinct_position(next, start);
            auto document = changed ? current_.document : move_->before.document;
            if (changed) {
                scene::set_world_position(document, move_->entity, next);
            }
            publish_scene(document, renderer::frame_needs_ray_scene(frame_));
            current_.document = std::move(document);
            move_->last_position = changed ? next : start;
            move_->changed = changed;
            sync_outline(index);
            workspace_.update_drag(current_.document.objects[index].position, dirty());
            const auto &world = move_->last_position;
            const auto format = [&](float meters) { return scene::format_distance_meters(meters, preferences_.always_meters); };
            const auto axis = std::get_if<TranslateConstraint>(&move_->constraint);
            const auto mode = !axis ? L"XZ" : local_translate_ ? L"Local" : L"World";
            const auto handle = !axis ? std::wstring{} : std::wstring(1, L"XYZ"[axis->axis]);
            workspace_.set_status(std::format(L"{} {}    World position  X {}   Y {}   Z {}",
                                              mode, handle, format(world.x), format(world.y), format(world.z)));
            scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
        } catch (const std::exception &error) {
            workspace_.set_status(wide(error.what()));
        }
    }

    void finish_move(bool cancel) {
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
            current_.revision = record_edit(std::move(move.before), current_.selection);
        }
        workspace_.set_status({});
        sync_document();
        overlay_dirty_ = true;
    }

    std::filesystem::path assets_;
    platform::Window window_;
    Workspace workspace_;
    platform::UiAutomation automation_;
    graphics::Device graphics_;
    platform::SystemUtilization utilization_;
    Renderer renderer_;
    ui::D3D12Compositor compositor_;
    AssetThumbnails thumbnails_;
    std::vector<Event> window_events_;
    std::vector<std::function<void()>> ui_callbacks_;
    Edit current_;
    std::deque<HistoryEntry> undo_, redo_;
    std::optional<Move> move_;
    std::optional<Bounds> selection_bounds_;
    std::optional<XMFLOAT4X4> selection_world_;
    std::vector<OverlayTriangle> overlay_;
    std::unordered_set<scene::EntityId> hidden_objects_;
    ViewportScene viewport_scene_;
    Camera camera_, bookmark_;
    std::filesystem::path path_;
    std::filesystem::path active_scene_, project_path_;
    scene::Project project_;
    std::optional<PendingAsset> pending_asset_;
    std::uint64_t scene_session_ = 0;
    bool project_assets_dirty_ = false;
    std::wstring name_;
    std::uint64_t next_revision_ = 1;
    std::uint64_t saved_revision_ = 0;
    FrameOptions frame_;
    EditorPreferences preferences_;
    std::filesystem::path preferences_path_;
    bool move_tool_ = false;
    bool local_translate_ = false;
    ui::Dirty scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
    SIZE scene_extent_{};
    std::uint64_t scene_submission_ = 0;
    bool overlay_dirty_ = true;
    bool present_dirty_ = true;
    bool scene_waits_for_ui_ = false;
    bool transition_prompt_ = false;
    bool closed_ = false;
    bool no_ao_override_ = false;
};

} // namespace

void run(const std::filesystem::path &assets, const std::filesystem::path &scene, bool warp, bool validation,
         bool ambient_occlusion, const std::filesystem::path &ui_script) {
    Editor(assets, scene, warp, validation, ambient_occlusion).run(ui_script);
}

} // namespace tajs::editor
