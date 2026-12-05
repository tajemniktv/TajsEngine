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
#include "engine/assets/native_import.h"
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/png.h"
#include "engine/platform/system_utilization.h"
#include "engine/platform/ui_automation.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/authoring.h"
#include "engine/scene/component_edit.h"
#include "engine/scene/components.h"
#include "engine/scene/level_migration.h"
#include "engine/scene/material_edit.h"
#include "engine/scene/material_properties.h"
#include "engine/scene/native_project.h"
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
#include <memory>
#include <stdexcept>
#include <unordered_map>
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
    std::shared_ptr<const assets::AssetDatabase> database;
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

using NativeImport = std::variant<assets::GltfAsset, assets::AssetPayload>;
struct PendingNativeImport {
    std::filesystem::path source;
    assets::AssetId asset;
    std::uint64_t scene_session;
    bool use_as_environment;
    std::future<NativeImport> result;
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

scene::LocalLight *authored_light(SceneObject &object) {
    if (object.components.light) return &object.components.light->properties;
    return scene::is_local_light(object.shape) ? &object.light : nullptr;
}

float *light_value(SceneDocument &document, SceneObject *object, unsigned field) {
    auto *light = object ? authored_light(*object) : nullptr;
    if (object && !light) return nullptr;
    const unsigned color_start = static_cast<unsigned>(Field::LightRed);
    const unsigned color_end = static_cast<unsigned>(Field::LightBlue);
    if (field >= color_start && field <= color_end) {
        return &axis(light ? light->color : document.directional_color, field - color_start);
    }
    if (static_cast<Field>(field) == Field::LightIntensity) {
        return light ? &light->intensity : &document.directional_intensity;
    }
    if (!light) return nullptr;
    const auto kind = object->components.light ? object->components.light->kind
                     : object->shape == Shape::SpotLight ? scene::LightKind::Spot : scene::LightKind::Point;
    if (static_cast<Field>(field) == Field::LightRange) {
        return kind == scene::LightKind::Directional ? nullptr : &light->range;
    }
    const unsigned direction_start = static_cast<unsigned>(Field::LightDirectionX);
    const unsigned direction_end = static_cast<unsigned>(Field::LightDirectionZ);
    if (kind != scene::LightKind::Point && field >= direction_start && field <= direction_end) {
        return &axis(light->direction, field - direction_start);
    }
    if (kind != scene::LightKind::Spot) return nullptr;
    switch (static_cast<Field>(field)) {
        case Field::SpotInner: return &light->inner_degrees;
        case Field::SpotOuter: return &light->outer_degrees;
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
        if (scene.empty() || scene::is_project(scene) || scene::is_native_project(scene) || scene::is_native_level(scene)) {
            open(scene.empty() ? lab_path() : scene);
        } else {
            const auto legacy_lab = assets_ / L"lab.tajsproject";
            if (std::filesystem::exists(legacy_lab)) {
                project_ = scene::read_project(legacy_lab);
                project_path_ = legacy_lab;
            }
            current_.database = load_native_database(project_.native_database);
            saved_database_ = current_.database;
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
            if (!closed_) {
                for (const auto &event : workspace_.take_asset_events()) {
                    try {
                        dispatch_native_asset(event);
                    } catch (const std::exception &error) {
                        core::log_format(core::LogLevel::Warning, "assets", "Asset operation failed: {}", error.what());
                        set_asset_catalog();
                        workspace_.set_status(wide(error.what()));
                    }
                }
            }
            if (closed_) {
                break;
            }
            if (script && script->done()) break;
            finish_native_import();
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
                DWORD delay = waiting_for_scene ? 4 : (import_pending() || thumbnails_.pending()) ? 32 : 1000;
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
                    auto deadline = moving_camera || import_pending() || thumbnails_.pending()
                                      ? std::min(next_frame, frame_start + std::chrono::milliseconds(16)) : next_frame;
                    if (script_delay.count() > 0) deadline = std::min(deadline, tick + script_delay);
                    frame_timer.wait_until(deadline);
                    continue;
                }
            }
            if (const auto event = graphics_.frame_ready_event(); event && event != ready_frame_event) {
                const auto result = platform::wait_for_messages_or_event(
                    event, moving_camera || import_pending() || thumbnails_.pending() ? 16 : INFINITE);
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
            thumbnails_.append(graphics_, *commands, draw, *current_.database, workspace_, images);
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
        const auto native = assets_ / L"Lab" / L"Lab.tproject";
        return std::filesystem::exists(native) ? native : assets_ / L"lab.tajsproject";
    }

    bool bundled(const std::filesystem::path &path) const {
        if (path.empty()) return false;
        std::error_code error;
        const auto directory = std::filesystem::weakly_canonical(path.parent_path(), error);
        if (error) return false;
        const auto root = std::filesystem::weakly_canonical(assets_, error);
        return !error && std::ranges::mismatch(root, directory, [](const auto &left, const auto &right) {
            return _wcsicmp(left.c_str(), right.c_str()) == 0;
        }).in1 == root.end();
    }

    std::filesystem::path scene_destination(const std::filesystem::path &path) const {
        return bundled(path) || scene::is_gltf(path) ? std::filesystem::path{} : path;
    }

    static std::shared_ptr<const assets::AssetDatabase> load_native_database(const std::filesystem::path &path) {
        return path.empty() ? std::make_shared<const assets::AssetDatabase>()
                            : std::make_shared<const assets::AssetDatabase>(assets::load_asset_database(path));
    }

    static std::shared_ptr<const assets::AssetDatabase> load_asset_catalog(const assets::NativeAssetStore &store) {
        return std::make_shared<const assets::AssetDatabase>(store.load_catalog());
    }

    void set_asset_catalog(assets::AssetId selected = {}, bool reset_selection = false) {
        if (!native_project_) {
            workspace_.set_native_assets(*current_.database, selected, reset_selection);
            return;
        }
        std::vector<assets::AssetRecord> records(current_.database->records().begin(), current_.database->records().end());
        records.reserve(records.size() + native_levels_.size());
        for (const auto &level : native_levels_) {
            auto name = level.metadata.name;
            if (name.find_first_not_of(" \t") == std::string::npos || name.find_first_of("/\\\r\n") != std::string::npos) {
                name = utf8(level.path.stem().wstring());
            }
            records.push_back({.id = level.metadata.id, .name = std::move(name), .folder = L"Levels",
                .source = {}, .source_key = {}, .revision = level.metadata.revision,
                .payload = std::make_shared<const assets::AssetPayload>(assets::LevelAsset{level.path})});
        }
        workspace_.set_native_assets(assets::AssetDatabase::from_records(records), selected, reset_selection);
    }

    void list_native_levels() {
        native_levels_ = native_project_->levels();
        project_.scenes.clear();
        for (const auto &level : native_levels_) project_.scenes.push_back(level.path);
    }

    void open_native(const std::filesystem::path &path) {
        const bool project_file = scene::is_native_project(path);
        const auto descriptor = project_file ? std::optional(path) : scene::find_native_project(path);
        if (!descriptor) throw std::runtime_error("The level must be inside its native project's Levels directory.");
        const bool changed_project = !native_project_ || native_project_->path() != *descriptor || project_file;
        auto next_project = changed_project ? std::make_unique<scene::NativeProject>(*descriptor) : nullptr;
        auto &project = next_project ? *next_project : *native_project_;
        const auto startup = project.startup_level();
        auto level = project.read_level(project_file ? startup : path);
        auto database = changed_project ? load_asset_catalog(project.asset_store()) : current_.database;
        const auto name = level.level.name.empty() ? level.path.stem().wstring() : wide(level.level.name);
        establish(level.level.document, name, scene_destination(level.path), level.path, database);
        if (changed_project) {
            native_project_ = std::move(next_project);
            project_ = {};
            project_.name = native_project_->descriptor().name;
            project_path_ = native_project_->path();
            saved_database_ = std::move(database);
            native_revisions_.clear();
            for (const auto &entry : native_project_->asset_store().entries()) {
                native_revisions_.emplace(entry.metadata.id, entry.metadata.revision);
            }
            thumbnails_.clear();
        }
        native_level_ = std::move(level);
        project_.startup_scene = startup;
        list_native_levels();
        set_asset_catalog({}, changed_project);
        workspace_.set_status((project_file ? L"Opened project " : L"Opened level ") +
                              (project_file ? project_name() : name_));
        sync_view();
    }

    void leave_native_project() {
        native_project_.reset();
        native_level_.reset();
        native_levels_.clear();
        native_revisions_.clear();
    }

    void open(const std::filesystem::path &source) {
        const auto path = std::filesystem::absolute(source).lexically_normal();
        if (scene::is_native_project(path) || scene::is_native_level(path)) {
            open_native(path);
            return;
        }
        if (scene::is_project(path)) {
            auto project = scene::read_project(path);
            const auto &startup = project.startup_scene;
            auto database = load_native_database(project.native_database);
            auto document = project.native_database.empty() ? scene::read_scene(startup) : scene::read_scene(startup, *database);
            if (project.native_database.empty() && !document.asset_database.empty()) {
                project.native_database = document.asset_database;
                database = load_native_database(project.native_database);
            }
            document.asset_database = project.native_database;
            establish(std::move(document), startup.stem().wstring(), scene_destination(startup), startup, database);
            leave_native_project();
            project_ = std::move(project);
            thumbnails_.clear();
            project_path_ = path;
            saved_database_ = std::move(database);
            workspace_.set_native_assets(*current_.database, {}, true);
            workspace_.set_status(L"Opened project " + project_name());
            sync_view();
            return;
        }
        const bool registered = std::ranges::contains(project_.scenes, path);
        const bool project_assets = registered && !project_.native_database.empty();
        auto document = project_assets ? scene::read_scene(path, *current_.database) : scene::read_scene(path);
        if (native_project_ || (!project_assets && !document.asset_database.empty() && document.asset_database != project_.native_database)) {
            auto database = load_native_database(document.asset_database);
            const auto catalog = document.asset_database;
            establish(std::move(document), path.stem().wstring(), scene_destination(path), path, database);
            leave_native_project();
            project_ = {};
            project_.name = utf8(path.stem().wstring());
            project_.startup_scene = path;
            project_.scenes = {path};
            project_.native_database = catalog;
            project_path_.clear();
            saved_database_ = std::move(database);
            workspace_.set_native_assets(*current_.database, {}, true);
            sync_view();
            return;
        }
        document.asset_database = project_.native_database;
        establish(std::move(document), path.stem().wstring(), scene_destination(path), path);
    }

    void establish(SceneDocument document, std::wstring name, std::filesystem::path destination,
                   std::filesystem::path source, std::shared_ptr<const assets::AssetDatabase> database = {}) {
        if (!database) database = current_.database;
        scene::resolve_scene_assets(document, *database);
        const auto frame = effective_frame(document);
        renderer_.set_scene(document, renderer::frame_needs_ray_scene(frame));
        renderer_.reset_surface_history();
        scene_dirty_ = ui::Dirty::Scene | ui::Dirty::View;
        hidden_objects_.clear();
        viewport_scene_ = {};
        frame_ = frame;
        current_ = {std::move(document), {}, next_revision_++, std::move(database)};
        undo_.clear();
        redo_.clear();
        move_.reset();
        saved_revision_ = current_.revision;
        ++scene_session_;
        name_ = std::move(name);
        path_ = std::move(destination);
        active_scene_ = std::move(source);
        native_level_.reset();
        camera_ = bookmark_ = scene::evaluate_scene_camera(current_.document);
        workspace_.set_status({});
        sync_document();
        workspace_.set_native_assets(*current_.database);
        workspace_.set_scene_session(scene_session_);
    }

    bool dirty() const {
        return current_.revision != saved_revision_ || (move_ && move_->changed);
    }

    bool assets_dirty() const { return current_.database != saved_database_; }

    enum class ProjectSave { SaveAs, Catalog };

    static std::uint64_t advance_revision(std::uint64_t revision) {
        if (revision == std::numeric_limits<std::uint64_t>::max()) throw std::overflow_error("Saved revision exhausted.");
        return revision + 1;
    }

    static bool same_asset(const assets::AssetRecord &left, const assets::AssetRecord &right) {
        return left.name == right.name && left.folder == right.folder && left.source == right.source &&
               left.source_key == right.source_key && left.shares_payload(right);
    }

    void write_native_changes(const assets::NativeDocumentWrite *level = nullptr) {
        auto &store = native_project_->asset_store();
        std::vector<assets::NativeAssetWrite> writes;
        std::vector<assets::NativeAssetDelete> deletions;
        if (assets_dirty()) {
            for (const auto &asset : current_.database->records()) {
                const auto *saved = saved_database_->find(asset.id);
                if (saved && same_asset(asset, *saved)) continue;
                auto record = asset;
                std::filesystem::path path;
                std::optional<std::uint64_t> expected;
                if (const auto revision = native_revisions_.find(asset.id); revision != native_revisions_.end()) {
                    record.revision = std::max(record.revision, advance_revision(revision->second));
                    if (saved) expected = revision->second;
                }
                if (saved && (saved->name != record.name || saved->folder != record.folder)) {
                    path = store.edited_path(record.id, record.name, record.folder);
                }
                writes.push_back({std::move(record), expected, std::move(path)});
            }
            for (const auto &asset : saved_database_->records()) {
                if (!current_.database->find(asset.id)) deletions.push_back({asset.id, native_revisions_.at(asset.id)});
            }
        }
        std::optional<std::vector<scene::NativeLevelEntry>> saved_levels;
        const auto documents = level ? std::span(level, 1) : std::span<const assets::NativeDocumentWrite>{};
        store.write(writes, documents, deletions, [&](assets::AssetId id) {
            if (!saved_levels) saved_levels = native_project_->levels();
            for (const auto &entry : *saved_levels) {
                if (level && level->path == entry.path) continue;
                if (std::ranges::contains(entry.metadata.dependencies, id)) {
                    throw std::runtime_error("An authored level refers to this asset: " + entry.path.string());
                }
            }
        });
        for (const auto &write : writes) native_revisions_[write.record.id] = write.record.revision;
        saved_database_ = current_.database;
    }

    bool save_native_level(bool use_picker) {
        if (bundled(project_path_)) return save_native_project(ProjectSave::SaveAs);
        auto destination = path_;
        if (use_picker || destination.empty()) {
            const auto suggestion = native_project_->levels_directory() / (name_ + L".tlevel");
            destination = window_.select_scene_destination(suggestion.wstring(), true);
        }
        if (destination.empty()) return false;
        destination = std::filesystem::weakly_canonical(std::filesystem::absolute(destination));
        const auto *expected = native_level_ && native_level_->path == destination ? &*native_level_ : nullptr;
        scene::NativeLevel level{expected ? expected->level.id : assets::new_asset_id(),
                                 expected ? expected->level.name : utf8(destination.stem().wstring()),
                                 expected ? advance_revision(expected->level.revision) : 1,
                                 current_.document};
        auto write = native_project_->level_write(destination, level, expected);
        write_native_changes(&write);
        native_level_ = scene::NativeLevelSnapshot{std::move(level), write.path, std::move(write.contents)};
        active_scene_ = path_ = native_level_->path;
        name_ = wide(native_level_->level.name);
        saved_revision_ = current_.revision;
        list_native_levels();
        set_asset_catalog();
        workspace_.set_status(L"Saved " + path_.filename().wstring());
        sync_view();
        return true;
    }

    bool save_native_project(ProjectSave mode) {
        if (mode == ProjectSave::Catalog && !bundled(project_path_)) {
            write_native_changes();
            workspace_.set_status(L"Saved project assets");
            sync_view();
            return true;
        }
        const auto destination = window_.select_project_destination(project_path_.filename().wstring(), true);
        if (destination.empty()) return false;
        if (bundled(destination)) throw std::runtime_error("Save a copy outside the installed Lab folder.");

        std::vector<assets::NativeAssetWrite> writes;
        for (const auto &asset : current_.database->records()) writes.push_back({asset, std::nullopt, {}});
        std::vector<assets::NativeDocumentWrite> documents;
        const auto source_levels = native_project_->levels_directory();
        const auto active = native_level_ ? native_level_->path.lexically_relative(source_levels) : std::filesystem::path(L"Untitled.tlevel");
        for (const auto &entry : native_project_->levels()) {
            if (native_level_ && entry.path == native_level_->path) continue;
            auto level = native_project_->read_level(entry.path);
            documents.push_back({std::filesystem::path(L"Levels") / entry.path.lexically_relative(source_levels), std::nullopt,
                                 std::move(level.contents), entry.metadata.dependencies});
        }
        const auto id = native_level_ ? native_level_->level.id : assets::new_asset_id();
        const scene::NativeLevel level{id, utf8(name_), 1, current_.document};
        const auto relative_active = std::filesystem::path(L"Levels") / active;
        documents.push_back({relative_active, std::nullopt, scene::encode_native_level(level),
                             scene::scene_asset_references(level.document)});
        auto descriptor = native_project_->descriptor();
        descriptor.id = assets::new_asset_id();
        descriptor.name = utf8(destination.stem().wstring());
        descriptor.startup_level = id;
        scene::write_new_native_project(destination, descriptor, writes, std::move(documents));
        native_project_ = std::make_unique<scene::NativeProject>(destination);
        project_path_ = native_project_->path();
        native_level_ = native_project_->read_level(project_path_.parent_path() / relative_active);
        project_.name = descriptor.name;
        project_.startup_scene = active_scene_ = path_ = native_level_->path;
        saved_database_ = current_.database;
        saved_revision_ = current_.revision;
        native_revisions_.clear();
        for (const auto &entry : native_project_->asset_store().entries()) {
            native_revisions_.emplace(entry.metadata.id, entry.metadata.revision);
        }
        list_native_levels();
        set_asset_catalog();
        workspace_.set_status(L"Saved " + destination.filename().wstring());
        sync_view();
        return true;
    }

    void save_native_database(const std::filesystem::path &owner) {
        if (current_.database->records().empty() && project_.native_database.empty()) return;
        const bool new_database = project_.native_database.empty() || bundled(project_.native_database);
        auto destination = new_database ? std::filesystem::absolute(owner).lexically_normal() : project_.native_database;
        if (new_database) {
            destination.replace_extension(L".tajsassets");
            if (std::filesystem::exists(destination)) {
                throw std::runtime_error("A separate asset database already exists beside this file. Choose a different name.");
            }
        }
        if (new_database || current_.database != saved_database_) assets::save_asset_database(destination, *current_.database);
        project_.native_database = destination;
        saved_database_ = current_.database;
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
        if (native_project_) return save_native_level(use_picker);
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
        save_native_database(!project_path_.empty() && !bundled(project_path_) ? project_path_ : destination);
        auto document = current_.document;
        document.asset_database = project_.native_database;
        scene::save_scene_file(destination, document);
        current_.document.asset_database = document.asset_database;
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

    void finish_before_project_change(Continuation proceed) {
        finish_before_leaving([this, proceed = std::move(proceed)]() mutable {
            if (assets_dirty()) {
                confirm_leave(L"Save changes to the project asset catalog before leaving?",
                              [this] { return save_project(ProjectSave::Catalog); }, std::move(proceed));
            } else {
                proceed();
            }
        });
    }

    bool save_project(ProjectSave mode = ProjectSave::SaveAs) {
        if (native_project_) return save_native_project(mode);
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
        if (choose_destination && (active_scene_.empty() || scene::is_gltf(active_scene_) || dirty()) && !save(false)) {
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
        save_native_database(destination);
        project.native_database = project_.native_database;
        scene::save_project_file(destination, project);
        project_ = std::move(project);
        project_path_ = std::filesystem::absolute(destination).lexically_normal();
        workspace_.set_status(L"Saved " + destination.filename().wstring());
        sync_view();
        return true;
    }

    bool import_pending() const { return pending_native_import_.has_value(); }

    void begin_native_import(const std::filesystem::path &source, assets::AssetKind kind, assets::AssetId existing = {},
                             bool use_as_environment = false) {
        if (source.empty() || import_pending()) return;
        const auto path = std::filesystem::weakly_canonical(std::filesystem::absolute(source));
        auto task = std::async(std::launch::async, [path, kind]() -> NativeImport {
            if (scene::is_gltf(path)) return assets::load_gltf(path);
            return assets::read_texture_source(path, kind);
        });
        pending_native_import_ = PendingNativeImport{path, existing, scene_session_, use_as_environment, std::move(task)};
        workspace_.set_assets_busy(true);
        workspace_.set_status((existing ? L"Reimporting " : L"Importing ") + path.filename().wstring());
    }

    void finish_native_import() {
        if (!pending_native_import_ || pending_native_import_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        auto pending = std::move(*pending_native_import_);
        pending_native_import_.reset();
        workspace_.set_assets_busy(false);
        if (pending.scene_session != scene_session_) return;
        try {
            auto source = pending.result.get();
            auto edited = *current_.database;
            auto asset = pending.asset;
            if (const auto *gltf = std::get_if<assets::GltfAsset>(&source)) {
                const auto prefab = assets::import_gltf_prefab(edited, pending.source, *gltf, static_cast<bool>(asset));
                if (!asset) asset = prefab;
            } else {
                asset = assets::import_texture_asset(edited, pending.source, std::get<assets::AssetPayload>(std::move(source)),
                                                     static_cast<bool>(asset));
            }
            std::optional<SceneDocument> document;
            if (pending.use_as_environment) {
                document = current_.document;
                auto &environment = authored_environment(*document);
                environment.texture = asset;
                environment.source.clear();
                environment.encoded.reset();
            }
            change_native_assets(std::move(edited), asset, static_cast<bool>(pending.asset) || pending.use_as_environment,
                                 std::move(document));
            workspace_.set_status((pending.asset ? L"Reimported " : L"Imported ") + pending.source.filename().wstring());
        } catch (const std::exception &error) {
            core::log_format(core::LogLevel::Warning, "assets", "Import failed: {}", error.what());
            workspace_.set_status(wide(error.what()));
        }
    }

    void change_native_assets(assets::AssetDatabase database, assets::AssetId selected, bool affects_scene,
                              std::optional<SceneDocument> authored = std::nullopt,
                              std::optional<Selection> authored_selection = std::nullopt) {
        finish_move(false);
        auto next = std::make_shared<const assets::AssetDatabase>(std::move(database));
        auto document = authored ? std::move(*authored) : current_.document;
        if (affects_scene) {
            scene::resolve_scene_assets(document, *next);
            publish_scene(document, renderer::frame_needs_ray_scene(frame_));
        }
        const auto selection = authored_selection.value_or(current_.selection);
        const auto previous_revision = current_.revision;
        const auto revision = record_edit(std::move(current_), selection);
        current_ = {std::move(document), selection, authored ? revision : previous_revision, std::move(next)};
        thumbnails_.clear();
        if (affects_scene) sync_document();
        else sync_view();
        set_asset_catalog(selected);
        workspace_.set_status(L"Project assets edited");
    }

    void check_asset_scene_references(assets::AssetId asset) const {
        if (std::ranges::contains(scene::scene_asset_references(current_.document), asset)) {
            throw std::runtime_error("Remove the asset's references in the current scene before deleting it.");
        }
        if (native_project_) {
            for (const auto &entry : native_project_->levels()) {
                if (native_level_ && entry.path == native_level_->path) continue;
                if (std::ranges::contains(entry.metadata.dependencies, asset)) {
                    throw std::runtime_error("A saved level references this asset. Update that level first.");
                }
            }
            return;
        }
        auto paths = project_.scenes;
        for (const auto &record : current_.database->records()) {
            if (const auto *level = record.get<assets::LevelAsset>(); level && !std::ranges::contains(paths, level->scene)) {
                paths.push_back(level->scene);
            }
        }
        for (const auto &path : paths) {
            if (scene::is_gltf(path)) continue;
            const auto document = scene::read_scene(path, *current_.database);
            if (std::ranges::contains(scene::scene_asset_references(document), asset)) {
                throw std::runtime_error("A saved project scene references this asset. Update that scene first.");
            }
        }
    }

    void place_native(const assets::AssetRecord &asset) {
        auto document = current_.document;
        const auto center = XMVectorAdd(XMLoadFloat3(&camera_.position), XMVectorScale(camera_.forward(), 3.0f));
        XMFLOAT3 position;
        XMStoreFloat3(&position, center);
        scene::EntityId entity = 0;
        if (asset.get<assets::StaticMeshAsset>()) {
            entity = scene::place_mesh(document, asset.id, asset.name, position);
        } else if (const auto *prefab = asset.get<assets::PrefabAsset>()) {
            const auto ids = scene::instantiate_prefab(document, *prefab, *current_.database, 0, position);
            if (ids.empty()) return;
            entity = ids.front();
        } else {
            throw std::runtime_error("Only static meshes and prefabs can be placed in a level.");
        }
        change(std::move(document), {entity});
    }

    void dispatch_native_asset(const AssetEvent &event) {
        using enum AssetAction;
        if (transition_prompt_ || (event.scene_session && event.scene_session != scene_session_)) return;
        if (event.action == SetEntityProperty) {
            if (event.scene_session != scene_session_) return;
            auto document = current_.document;
            const auto text = event.value ? std::optional(utf8(*event.value)) : std::nullopt;
            if (scene::apply_property_edit(document, {event.entity, event.property, text})) {
                change(std::move(document), current_.selection);
            }
            return;
        }
        if (event.action == CreateSlotInstance) {
            if (!event.value) return;
            auto database = *current_.database;
            const auto instance = database.create(utf8(*event.value), assets::MaterialInstanceAsset{.parent = event.asset}, L"Materials");
            auto document = current_.document;
            scene::set_material_slot(document, event.entity, event.property, instance);
            change_native_assets(std::move(database), instance, true, std::move(document));
            return;
        }
        if (event.action == AddComponent || event.action == RemoveComponent || event.action == MakeActive) {
            using enum scene::ComponentOperation;
            const auto operation = event.action == AddComponent ? Attach : event.action == RemoveComponent ? Remove : Activate;
            auto document = current_.document;
            scene::edit_entity_component(document, event.entity, operation, event.property, event.reference,
                                         event.value ? std::filesystem::path(*event.value) : std::filesystem::path{});
            change(std::move(document), {event.entity});
            return;
        }
        if (event.action == Import) {
            if (import_pending()) return;
            const auto source = event.value ? std::filesystem::path(*event.value)
                : event.kind == assets::AssetKind::Texture2D ? window_.select_material_texture()
                : event.kind == assets::AssetKind::EnvironmentTexture ? window_.select_environment()
                : window_.select_mesh_asset();
            begin_native_import(source, event.kind);
            return;
        }
        if (event.action == Save) {
            save_project(project_path_.empty() || bundled(project_path_) ? ProjectSave::SaveAs : ProjectSave::Catalog);
            return;
        }
        if (native_project_) {
            const auto level = std::ranges::find_if(native_levels_, [&](const auto &entry) {
                return entry.metadata.id == event.asset;
            });
            if (level != native_levels_.end()) {
                if (event.action != OpenLevel) throw std::runtime_error("Use Save Level As to create an editable copy of a level.");
                finish_before_leaving([this, path = level->path] { open(path); });
                return;
            }
            if (event.action == Create && event.kind == assets::AssetKind::Level) {
                throw std::runtime_error("Use New Level and Save Level to create an independently stored level.");
            }
        }
        const auto *record = current_.database->find(event.asset);
        if (!record && event.action != Create && event.action != AssignMaterial) throw std::runtime_error("Select an existing asset.");
        if (event.action == Reimport) {
            if (record->source.empty()) throw std::runtime_error("This asset has no external source.");
            begin_native_import(record->source, record->kind(), record->id);
            return;
        }
        if (event.action == Place) {
            place_native(*record);
            return;
        }
        if (event.action == OpenLevel) {
            const auto *level = record->get<assets::LevelAsset>();
            if (!level) throw std::runtime_error("Select a level asset.");
            finish_before_leaving([this, path = level->scene] { open(path); });
            return;
        }
        if (event.action == AssignMaterial || event.action == SetEnvironment) {
            auto document = current_.document;
            if (event.action == AssignMaterial) {
                const auto object = std::ranges::find(document.objects, event.entity, &SceneObject::id);
                if (object == document.objects.end() || !object->components.mesh_renderer) {
                    throw std::runtime_error("Select an entity with a Static Mesh Component.");
                }
                const auto *mesh = current_.database->find(object->components.mesh_renderer->mesh);
                if (!mesh || !mesh->get<assets::StaticMeshAsset>()) throw std::runtime_error("The mesh asset is missing.");
                const auto &slots = mesh->get<assets::StaticMeshAsset>()->slots;
                const auto &slot = event.property.empty() ? slots.at(event.slot).identifier() : event.property;
                scene::set_material_slot(document, event.entity, slot, event.asset);
            } else {
                const auto entity = event.entity ? event.entity : document.active_environment;
                auto object = std::ranges::find(document.objects, entity, &SceneObject::id);
                auto &environment = object != document.objects.end() && object->components.environment
                    ? *object->components.environment : document.environment;
                if (&environment == &document.environment) document.active_environment = 0;
                environment.texture = event.asset;
                environment.source.clear();
                environment.encoded.reset();
            }
            change(std::move(document), current_.selection);
            return;
        }

        auto database = *current_.database;
        const auto value = event.value ? utf8(*event.value) : std::string{};
        auto selected = event.asset;
        bool propagate = false;
        switch (event.action) {
        case Create:
            if (event.kind == assets::AssetKind::Material) {
                selected = database.create(value, assets::MaterialAsset{}, L"Materials");
            } else if (event.kind == assets::AssetKind::MaterialInstance) {
                selected = database.create(value, assets::MaterialInstanceAsset{.parent = event.reference, .overrides = {}, .overridden = {}}, L"Materials");
            } else if (event.kind == assets::AssetKind::Prefab) {
                auto composition = scene::capture_prefab(current_.document, event.entity);
                composition.role = event.composition_role;
                const auto folder = composition.role == assets::CompositionRole::Scene ? L"Scenes" : L"Blueprints";
                selected = database.create(value, std::move(composition), folder);
            } else if (event.kind == assets::AssetKind::Level && !active_scene_.empty() && !scene::is_gltf(active_scene_)) {
                selected = database.create(value, assets::LevelAsset{active_scene_}, L"Levels");
            } else {
                throw std::runtime_error("Import a source file to create this asset type.");
            }
            break;
        case Duplicate: selected = database.duplicate(event.asset, value); break;
        case UpdatePrefab: {
            const auto *previous = record->get<assets::PrefabAsset>();
            if (!previous) throw std::runtime_error("Select a Blueprint or reusable Scene.");
            auto composition = scene::capture_prefab(current_.document, event.entity);
            composition.role = previous->role;
            database.replace(event.asset, std::move(composition));
            break;
        }
        case Rename: database.rename(event.asset, value); break;
        case Move: database.move(event.asset, event.value ? std::filesystem::path(*event.value) : std::filesystem::path{}); break;
        case Delete:
            check_asset_scene_references(event.asset);
            database.erase(event.asset);
            selected = {};
            break;
        case SetMaterialParent: {
            const auto *asset = record->get<assets::MaterialInstanceAsset>();
            if (!asset) throw std::runtime_error("Select a material instance.");
            auto instance = *asset;
            instance.parent = event.reference;
            database.replace(event.asset, std::move(instance));
            propagate = true;
            break;
        }
        case SetMaterialParameter:
            if (!database.set_material_parameter(event.asset, event.property, event.value ? std::optional<std::string_view>(value) : std::nullopt)) return;
            propagate = true;
            break;
        case SetMaterialTexture: {
            const auto binding = event.texture_binding ? event.texture_binding
                : event.value ? std::optional(assets::AssetTextureBinding{event.reference}) : std::nullopt;
            database.set_material_texture(event.asset, event.property, binding);
            propagate = true;
            break;
        }
        case SetMeshSlotMaterial: {
            const auto *asset = record->get<assets::StaticMeshAsset>();
            if (!asset) throw std::runtime_error("Select a static mesh.");
            auto mesh = *asset;
            mesh.slots.at(event.slot).material = event.reference;
            database.replace(event.asset, std::move(mesh));
            propagate = true;
            break;
        }
        case SetMeshCollision: {
            const auto *asset = record->get<assets::StaticMeshAsset>();
            if (!asset || event.slot > static_cast<unsigned>(assets::SharedCollision::MeshTriangles)) {
                throw std::runtime_error("Select a mesh and a collision mode.");
            }
            const auto mode = static_cast<assets::SharedCollision>(event.slot);
            if (asset->collision == mode) return;
            auto mesh = *asset;
            mesh.collision = mode;
            database.replace(event.asset, std::move(mesh));
            break;
        }
        case SetTextureColorSpace:
        case SetTextureCompression:
        case SetTextureMipmaps: {
            const auto *asset = record->get<assets::Texture2DAsset>();
            if (!asset) throw std::runtime_error("Select a Texture 2D asset.");
            auto texture = *asset;
            if (event.action == SetTextureColorSpace) {
                if (value == "srgb") texture.color_space = assets::TextureColorSpace::SRgb;
                else if (value == "linear") texture.color_space = assets::TextureColorSpace::Linear;
                else if (value == "automatic") texture.color_space = assets::TextureColorSpace::Automatic;
                else throw std::invalid_argument("Expected automatic, srgb, or linear.");
            } else if (event.action == SetTextureCompression) {
                using enum assets::TextureCompression;
                if (value == "none") texture.compression = None;
                else if (value == "bc1") texture.compression = BC1;
                else if (value == "bc3") texture.compression = BC3;
                else if (value == "bc5") texture.compression = BC5;
                else if (value == "bc7") texture.compression = BC7;
                else throw std::invalid_argument("Expected none, bc1, bc3, bc5, or bc7.");
                if (texture.compression != None) {
                    const auto [width, height] = platform::texture_image_dimensions(texture.image->encoded);
                    if (width % 4 || height % 4) throw std::invalid_argument("Block compression needs width and height divisible by four.");
                    if (texture.compression == BC5 && texture.color_space == assets::TextureColorSpace::SRgb) {
                        throw std::invalid_argument("BC5 needs a linear or automatic color space.");
                    }
                }
            } else if (value == "true" || value == "false") {
                texture.generate_mips = value == "true";
            } else {
                throw std::invalid_argument("Mip generation expects true or false.");
            }
            if (texture.compression == assets::TextureCompression::BC5 && texture.color_space == assets::TextureColorSpace::SRgb) {
                throw std::invalid_argument("BC5 needs a linear or automatic color space.");
            }
            database.replace(event.asset, std::move(texture));
            propagate = true;
            break;
        }
        default: throw std::logic_error("Unexpected asset authoring operation.");
        }
        change_native_assets(std::move(database), selected, propagate);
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
        const auto authored_camera = scene::evaluate_scene_camera(current_.document);
        for (auto *camera : {&camera_, &bookmark_}) {
            camera->near_distance_m = authored_camera.near_distance_m;
            camera->far_distance_m = authored_camera.far_distance_m;
            camera->vertical_fov_degrees = authored_camera.vertical_fov_degrees;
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
        const auto database = current_.database;
        const auto camera_changed = document.active_camera != current_.document.active_camera;
        if (update_geometry) scene::resolve_scene_assets(document, *database);
        const auto frame = effective_frame(document);
        const bool ray_scene = renderer::frame_needs_ray_scene(frame);
        if (update_geometry || document.environment != current_.document.environment ||
            (ray_scene && !renderer::frame_needs_ray_scene(frame_))) {
            publish_scene(document, ray_scene);
        }
        const auto revision = record_edit(std::move(current_), selection);
        current_ = {std::move(document), selection, revision, database};
        frame_ = frame;
        scene_dirty_ = scene_dirty_ | ui::Dirty::Scene;
        if (camera_changed) camera_ = scene::evaluate_scene_camera(current_.document);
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
        const bool assets_changed = current_.database != entry.snapshot.database;
        const bool camera_changed = current_.document.active_camera != entry.snapshot.document.active_camera;
        const auto frame = effective_frame(entry.snapshot.document);
        publish_scene(entry.snapshot.document, renderer::frame_needs_ray_scene(frame));
        const auto next_entity_id = std::max(current_.document.next_entity_id, entry.snapshot.document.next_entity_id);
        to.push_back({std::move(current_), entry.snapshot.selection});
        to.back().snapshot.selection = entry.return_selection;
        current_ = std::move(entry.snapshot);
        from.pop_back();
        current_.document.next_entity_id = next_entity_id;
        frame_ = frame;
        if (camera_changed) camera_ = scene::evaluate_scene_camera(current_.document);
        sync_camera_clip();
        workspace_.set_status({});
        sync_document();
        if (assets_changed) {
            thumbnails_.clear();
            set_asset_catalog();
        }
    }

    void change_render_settings(RenderSettings settings) {
        if (current_.document.render_settings == settings) {
            frame_ = effective_frame(current_.document);
            scene_dirty_ = scene_dirty_ | ui::Dirty::View;
            sync_view();
            return;
        }
        auto document = current_.document;
        scene::set_level_render_settings(document, settings);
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

    static Camera &authored_camera(SceneDocument &document) {
        if (!document.active_camera) return document.camera;
        const auto entity = std::ranges::find(document.objects, document.active_camera, &SceneObject::id);
        return *entity->components.camera;
    }

    void change_camera_clip(RenderParameter field, const std::wstring &value) {
        auto document = current_.document;
        auto &camera = authored_camera(document);
        auto &distance = field == RenderParameter::CameraNear ? camera.near_distance_m : camera.far_distance_m;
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
            scene::validate_camera_clip(camera);
            change(std::move(document), current_.selection);
        } catch (...) {
            sync_view();
            throw;
        }
    }

    void use_viewport_camera() {
        auto document = current_.document;
        if (document.active_camera) {
            const scene::SceneTransforms transforms(document);
            const auto world_to_entity = XMMatrixInverse(nullptr, transforms.world(*transforms.index(document.active_camera)));
            auto &camera = authored_camera(document);
            camera = camera_;
            XMStoreFloat3(&camera.position, XMVector3TransformCoord(XMLoadFloat3(&camera_.position), world_to_entity));
            const auto forward = XMVector3Normalize(XMVector3TransformNormal(camera_.forward(), world_to_entity));
            camera.yaw = camera.pitch = 0;
            camera.turn(std::atan2(XMVectorGetX(forward), XMVectorGetZ(forward)),
                        std::asin(std::clamp(XMVectorGetY(forward), -1.f, 1.f)));
        } else {
            document.camera = camera_;
            if (native_project_) scene::promote_level_defaults(document);
        }
        change(std::move(document), current_.selection);
        workspace_.set_status(L"Set the level camera from the viewport.");
    }

    static scene::Environment &authored_environment(SceneDocument &document) {
        if (!document.active_environment) return document.environment;
        auto selected = std::ranges::find(document.objects, document.active_environment, &SceneObject::id);
        return *selected->components.environment;
    }

    void change_environment(scene::Environment environment) {
        scene::validate_environment(environment);
        if (environment == scene::scene_environment(current_.document)) {
            return;
        }
        auto document = current_.document;
        authored_environment(document) = std::move(environment);
        change(std::move(document), current_.selection);
    }

    void change_environment_number(RenderParameter field, const std::wstring &value) {
        auto environment = scene::scene_environment(current_.document);
        if (environment.source.empty() && !environment.texture) {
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
        const bool light_field = field >= first_light_value;
        const bool dimension = field >= first_size && field < roughness;
        const bool distance = object && (field == static_cast<unsigned>(Field::LightRange) ||
                                          (dimension && object->shape != Shape::Mesh));
        float *component = nullptr;
        if (light_field) {
            component = light_value(document, object, field);
        } else if (dimension && object && scene::has_geometry(object->shape)) {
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
        } else if (object && !object->components.light && scene::is_local_light(object->shape)) {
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
            if (native_project_) throw std::runtime_error("Import the texture and assign it in the material asset inspector.");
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
        if (native_project_ && (shape == Shape::Box || shape == Shape::Column)) {
            auto database = *current_.database;
            const auto kind = shape == Shape::Box ? assets::PrimitiveKind::Box : assets::PrimitiveKind::Column;
            const auto mesh = scene::ensure_primitive_asset(database, kind);
            object.shape = Shape::Mesh;
            object.name = shape == Shape::Box ? "Box" : "Column";
            object.components.mesh_renderer = scene::MeshRendererComponent{mesh, {}};
            document.objects.push_back(std::move(object));
            if (current_.database->find(mesh)) change(std::move(document), selection);
            else change_native_assets(std::move(database), {}, true, std::move(document), selection);
            return;
        }
        if (native_project_ && scene::is_local_light(shape)) {
            const auto kind = shape == Shape::SpotLight ? scene::LightKind::Spot : scene::LightKind::Point;
            object.shape = Shape::Group;
            object.components.light = scene::LightComponent{kind, {}};
        }
        document.objects.push_back(std::move(object));
        change(std::move(document), selection);
    }

    void new_level() {
        SceneDocument document;
        document.camera = scene::evaluate_scene_camera(current_.document);
        if (native_project_) {
            document.render_settings = native_project_->level_render_defaults();
            document.render_overrides = scene::RenderSettingMask{};
            scene::promote_level_defaults(document);
        }
        establish(std::move(document), L"Untitled", {}, {});
        set_asset_catalog();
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
                    if (scene::is_gltf(path)) {
                        begin_native_import(path, assets::AssetKind::StaticMesh);
                        break;
                    }
                    const bool project = scene::is_project(path) || scene::is_native_project(path) ||
                        (assets_dirty() && !std::ranges::contains(project_.scenes, std::filesystem::absolute(path).lexically_normal()));
                    auto complete = [this, path = std::move(path)] { open(path); };
                    if (project) finish_before_project_change(std::move(complete));
                    else finish_before_leaving(std::move(complete));
                }
                break;
            case Action::NewScene:
                finish_before_leaving([this] { new_level(); });
                break;
            case Action::OpenLab:
                finish_before_project_change([this] { open(lab_path()); });
                break;
            case Action::ProjectScenes: workspace_.show_project_scenes(project_, active_scene_, event.index != 0); break;
            case Action::ShowOutliner: workspace_.show_asset_browser(false); break;
            case Action::ShowAssets: workspace_.toggle_asset_browser(); break;
            case Action::ToggleOutputLog: workspace_.toggle_output_log(); break;
            case Action::ToggleDiagnostics: workspace_.toggle_diagnostics(); break;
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
                        new_level();
                    }
                    workspace_.hide_project_scene_tab(closing);
                });
                break;
            case Action::Save: save(false); break;
            case Action::SaveAs: save(true); break;
            case Action::SaveProject:
                if (native_project_ && dirty()) save(false);
                else save_project(native_project_ ? ProjectSave::Catalog : ProjectSave::SaveAs);
                break;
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
                if (const int index = selection_index(); index >= 0) {
                    auto document = current_.document;
                    if (auto *light = authored_light(document.objects[index])) {
                        light->shadows = !light->shadows;
                        change(std::move(document), current_.selection);
                    }
                }
                break;
            case Action::UseCamera: use_viewport_camera(); break;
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
            case Action::EngineSettings:
                workspace_.show_engine_preferences();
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
                    if (native_project_) {
                        begin_native_import(source, assets::AssetKind::EnvironmentTexture, {}, true);
                        break;
                    }
                    auto environment = scene::scene_environment(current_.document);
                    environment.texture = {};
                    environment.encoded.reset();
                    environment.source = std::filesystem::absolute(source).lexically_normal();
                    change_environment(std::move(environment));
                }
                break;
            case Action::ClearEnvironment:
                change_environment({});
                break;
            case Action::ResetSettings: {
                no_ao_override_ = false;
                auto document = current_.document;
                auto &environment = authored_environment(document);
                auto &camera = authored_camera(document);
                if (native_project_) {
                    document.render_settings = native_project_->level_render_defaults();
                    document.render_overrides = scene::RenderSettingMask{};
                    environment = {};
                    camera.near_distance_m = Camera::near_clip;
                    camera.far_distance_m = Camera::far_clip;
                    change(std::move(document), current_.selection);
                } else if (environment == scene::Environment{} && camera.near_distance_m == Camera::near_clip &&
                    camera.far_distance_m == Camera::far_clip) {
                    change_render_settings({});
                } else {
                    document.render_settings = {};
                    environment = {};
                    camera.near_distance_m = Camera::near_clip;
                    camera.far_distance_m = Camera::far_clip;
                    change(std::move(document), current_.selection);
                }
                break;
            }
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
                camera_ = event.action == Action::RestoreCamera ? bookmark_ : scene::evaluate_scene_camera(current_.document);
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
    std::unique_ptr<scene::NativeProject> native_project_;
    std::optional<scene::NativeLevelSnapshot> native_level_;
    std::vector<scene::NativeLevelEntry> native_levels_;
    std::unordered_map<assets::AssetId, std::uint64_t, assets::AssetIdHash> native_revisions_;
    std::optional<PendingNativeImport> pending_native_import_;
    std::shared_ptr<const assets::AssetDatabase> saved_database_;
    std::uint64_t scene_session_ = 0;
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
