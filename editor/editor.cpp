#include "editor/editor.h"

#include "editor/editor_settings_window.h"
#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "editor/workspace.h"
#include "engine/assets/gltf.h"
#include "engine/core/log.h"
#include "engine/platform/message_timer.h"
#include "engine/platform/png.h"
#include "engine/scene/units.h"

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

struct Move {
    Edit before;
    XMFLOAT3 ground_start;
    XMFLOAT3 object_start;
    XMFLOAT3 last_position;
    bool changed = false;
};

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
        : assets_(assets), window_(nullptr), workspace_(window_), graphics_(window_.viewport(), warp, validation),
          renderer_(graphics_, assets_), no_ao_override_(!ambient_occlusion) {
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

    void run() {
        window_.show();
        using Clock = platform::MessageTimer::Clock;
        platform::MessageTimer frame_timer;
        auto previous_tick = Clock::now();
        Clock::time_point last_frame{};
        Clock::time_point next_frame{};
        HANDLE ready_frame_event = nullptr;
        unsigned frame_limit = 0;
        double displayed_frame_seconds = 0;
        while (!closed_ && window_.poll()) {
            const auto tick = Clock::now();
            const float elapsed = std::min(0.05f, std::chrono::duration<float>(tick - previous_tick).count());
            previous_tick = tick;
            for (auto events = workspace_.take_events(); !events.empty() && !closed_; events = workspace_.take_events()) {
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
            finish_asset_operation();
            handle_keys();
            const SIZE size = window_.viewport_size();
            for (const auto &event : window_.take_pointer_events()) {
                handle_pointer(event, size);
            }
            const bool moving_camera = update_camera(elapsed);
            const bool window_redraw = window_.take_redraw();
            redraw_ = redraw_ || moving_camera || window_redraw;
            if (size.cx <= 0 || size.cy <= 0 || (!redraw_ && !preferences_.realtime_viewport)) {
                last_frame = {};
                next_frame = {};
                displayed_frame_seconds = 0;
                window_.wait_for_events(pending_asset_ ? 32 : INFINITE);
                continue;
            }
            if (frame_limit != preferences_.frame_limit) {
                frame_limit = preferences_.frame_limit;
                next_frame = {};
            }
            const auto frame_start = Clock::now();
            if (frame_start < next_frame) {
                const auto deadline = moving_camera || pending_asset_
                                      ? std::min(next_frame, frame_start + std::chrono::milliseconds(16)) : next_frame;
                frame_timer.wait_until(deadline);
                continue;
            }
            if (const auto event = graphics_.frame_ready_event(); event && event != ready_frame_event) {
                const auto result = platform::wait_for_messages_or_event(event, moving_camera || pending_asset_ ? 16 : INFINITE);
                if (result != WAIT_FAILED) {
                    if (result == WAIT_OBJECT_0) {
                        ready_frame_event = event;
                    }
                    // Poll and apply input again after the presentation queue makes room.
                    continue;
                }
            }
            if (frame_limit != 0) {
                const auto period = std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1.0 / frame_limit));
                // Keep the cadence through small wake-up delays, but never catch up missed frames.
                next_frame = next_frame != Clock::time_point{} && frame_start - next_frame < period
                             ? next_frame + period : frame_start + period;
            }
            if (last_frame != Clock::time_point{}) {
                const auto since_last = std::chrono::duration<double>(frame_start - last_frame).count();
                if (since_last > 0.0) {
                    displayed_frame_seconds = displayed_frame_seconds > 0.0
                                              ? std::lerp(displayed_frame_seconds, since_last, 0.15) : since_last;
                }
            }
            last_frame = frame_start;
            renderer_.resize(static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
            renderer_.draw(camera_, frame_, FrameDestination::Window, selection_bounds_ ? &*selection_bounds_ : nullptr);
            ready_frame_event = nullptr;
            const auto path_samples = renderer_.path_samples();
            const float displayed_fps = preferences_.realtime_viewport && displayed_frame_seconds > 0.0
                                       ? static_cast<float>(1.0 / displayed_frame_seconds) : 0.0f;
            workspace_.set_timings(renderer_.timings(), renderer_.frame_plan(), path_samples, displayed_fps);
            const bool reference_pending = frame_.output == Output::PathReference && path_samples != 0 &&
                                           path_samples < frame_.reference_samples;
            const bool temporal_pending = frame_.output == Output::Lighting && frame_.temporal_antialiasing &&
                                          renderer_.temporal_pending();
            redraw_ = reference_pending || temporal_pending;
        }
        graphics_.wait_idle();
    }

private:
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
    }

    bool dirty() const {
        return current_.revision != saved_revision_ || (move_ && move_->changed);
    }

    bool finish_before_leaving() {
        finish_move(false);
        if (!dirty()) {
            return true;
        }
        const int answer = MessageBoxW(window_.handle(), L"Save changes to this scene before leaving it?",
                                       L"TajsEngine", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
        return answer == IDNO || (answer == IDYES && save(false));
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

    bool finish_before_project_change() {
        if (!finish_before_leaving()) {
            return false;
        }
        if (!project_assets_dirty_) {
            return true;
        }
        const int answer = MessageBoxW(window_.handle(), L"Save changes to the project asset catalog?",
                                       L"TajsEngine", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
        return answer == IDNO || (answer == IDYES && save_project(false));
    }

    bool save_project(bool choose_destination = true) {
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
        if ((active_scene_.empty() || dirty()) && !save(false)) {
            return false;
        }
        auto project = project_;
        if (choose_destination || project.name.empty()) {
            project.name = utf8(destination.stem().wstring());
        }
        if (choose_destination || project.startup_scene.empty()) {
            project.startup_scene = active_scene_;
        }
        if (std::ranges::find(project.scenes, active_scene_) == project.scenes.end()) {
            project.scenes.push_back(active_scene_);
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
        redraw_ = true;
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
    }

    void change_viewport_visibility(std::unordered_set<scene::EntityId> hidden, bool sun_hidden) {
        auto staged = viewport_scene(current_.document, hidden, sun_hidden);
        renderer_.set_scene(staged.document(current_.document), renderer::frame_needs_ray_scene(frame_));
        hidden_objects_ = std::move(hidden);
        viewport_scene_ = std::move(staged);
        renderer_.reset_surface_history();
        sync_outliner();
        sync_outline(selection_index());
        redraw_ = true;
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
        if (current_.selection.directional_light) {
            return light_selection;
        }
        if (current_.selection.id == 0) {
            return no_selection;
        }
        const auto &objects = current_.document.objects;
        const auto selected = std::ranges::find(objects, current_.selection.id, &SceneObject::id);
        return selected == objects.end() ? no_selection : static_cast<int>(selected - objects.begin());
    }

    void sync_inspector() {
        const int index = selection_index();
        sync_outline(index);
        workspace_.set_inspector(current_.document, index);
    }

    void sync_outline(int index) {
        selection_bounds_.reset();
        if (index >= 0 && !viewport_scene_.is_hidden(index)) {
            const scene::SceneTransforms transforms(current_.document);
            selection_bounds_ = scene::object_bounds(current_.document.objects[index], transforms.world(index));
        }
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
        redraw_ = true;
        SetFocus(window_.viewport());
    }

    void select(Selection selection) {
        current_.selection = selection;
        sync_inspector();
        redraw_ = true;
    }

    void remember(Edit previous) {
        undo_.push_back(std::move(previous));
        if (undo_.size() > 64) {
            undo_.pop_front();
        }
        redo_.clear();
        current_.revision = next_revision_++;
    }

    void change(SceneDocument document, Selection selection, bool update_geometry = true) {
        const auto frame = effective_frame(document);
        const bool ray_scene = renderer::frame_needs_ray_scene(frame);
        if (update_geometry || document.environment != current_.document.environment ||
            (ray_scene && !renderer::frame_needs_ray_scene(frame_))) {
            publish_scene(document, ray_scene);
        }
        remember(std::move(current_));
        current_ = {std::move(document), selection, current_.revision};
        frame_ = frame;
        sync_camera_clip();
        workspace_.set_status({});
        if (update_geometry) {
            sync_document();
        } else {
            sync_view();
        }
    }

    void restore(std::deque<Edit> &from, std::deque<Edit> &to) {
        finish_move(false);
        if (from.empty()) {
            return;
        }
        const auto frame = effective_frame(from.back().document);
        publish_scene(from.back().document, renderer::frame_needs_ray_scene(frame));
        const auto next_entity_id = std::max(current_.document.next_entity_id, from.back().document.next_entity_id);
        to.push_back(std::move(current_));
        current_ = std::move(from.back());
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
            auto &name = object->name;
            const auto updated = utf8(value);
            if (name == updated) {
                return;
            }
            name = updated;
            change(std::move(document), current_.selection);
            return;
        }
        const unsigned first_axis = static_cast<unsigned>(Field::X);
        const unsigned first_size = static_cast<unsigned>(Field::Width);
        const unsigned roughness = static_cast<unsigned>(Field::Roughness);
        const unsigned first_light_value = static_cast<unsigned>(Field::LightRed);
        const unsigned last_light_value = static_cast<unsigned>(Field::SpotOuter);
        if (field == roughness || field == static_cast<unsigned>(Field::Metallic) ||
            (field >= static_cast<unsigned>(Field::Opacity) && field < static_cast<unsigned>(Field::OpticalX))) {
            if (object && scene::has_geometry(object->shape) &&
                edit_material_field(document, *object, static_cast<Field>(field), value)) {
                change(std::move(document), current_.selection);
            }
            return;
        }
        if (field < first_axis || field > last_light_value) {
            return;
        }
        const bool local_light = object && scene::is_local_light(object->shape);
        const bool light_field = field >= first_light_value;
        const bool dimension = field >= first_size && field < roughness;
        const bool distance = object && (field < first_size || field == static_cast<unsigned>(Field::LightRange) ||
                                          (dimension && object->shape != Shape::Mesh));
        float *component = nullptr;
        if (light_field) {
            if (local_light || selection == light_selection) {
                component = light_value(document, object, field);
            }
        } else if (dimension && object && !local_light) {
            component = &axis(object->size, field - first_size);
        } else if (field < first_size) {
            auto &position = object ? object->position : document.direction_to_light;
            component = &axis(position, field - first_axis);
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

    bool edit_material_field(SceneDocument &document, const SceneObject &object, Field field, const std::wstring &text) {
        using scene::MaterialProperty;
        struct Scalar {
            Field field;
            MaterialProperty property;
            float assets::SurfaceMaterial::*member;
        };
        static constexpr Scalar scalars[]{
            {Field::Roughness, MaterialProperty::Roughness, &assets::SurfaceMaterial::roughness},
            {Field::Metallic, MaterialProperty::Metallic, &assets::SurfaceMaterial::metallic},
            {Field::Opacity, MaterialProperty::Opacity, &assets::SurfaceMaterial::opacity},
            {Field::AlphaCutoff, MaterialProperty::AlphaCutoff, &assets::SurfaceMaterial::alpha_cutoff},
            {Field::NormalScale, MaterialProperty::NormalScale, &assets::SurfaceMaterial::normal_scale},
            {Field::OcclusionStrength, MaterialProperty::OcclusionStrength, &assets::SurfaceMaterial::occlusion_strength},
        };
        if (const auto scalar = std::ranges::find(scalars, field, &Scalar::field); scalar != std::end(scalars)) {
            if (displayed_value(object.material.*(scalar->member)) == text) {
                return false;
            }
            return scene::set_material_property(document, object.id, scalar->property,
                                                number_from(text, std::numeric_limits<float>::max()));
        }
        auto emission = object.material.emission;
        auto &channel = axis(emission, static_cast<unsigned>(field) - static_cast<unsigned>(Field::EmissionRed));
        if (displayed_value(channel) == text) {
            return false;
        }
        channel = number_from(text, std::numeric_limits<float>::max());
        return scene::set_material_property(document, object.id, MaterialProperty::Emission, emission);
    }

    void edit_optical_material(const Event &event) {
        using scene::MaterialProperty;
        const int index = selection_index();
        if (index < 0 || !scene::has_geometry(current_.document.objects[index].shape)) {
            return;
        }
        auto document = current_.document;
        const auto &object = document.objects[index];
        const auto property = static_cast<MaterialProperty>(event.material_property);
        auto value = scene::material_property_value(object, property);
        if (auto *scalar = std::get_if<float>(&value)) {
            const bool distance = property == MaterialProperty::Thickness || property == MaterialProperty::AttenuationDistance;
            if (displayed_value(*scalar, distance) == event.value) {
                return;
            }
            *scalar = distance ? scene::parse_distance_meters(utf8(event.value))
                               : number_from(event.value, std::numeric_limits<float>::max());
        } else if (auto *color = std::get_if<XMFLOAT3>(&value)) {
            auto &channel = axis(*color, static_cast<unsigned>(event.index) - static_cast<unsigned>(Field::OpticalX));
            if (displayed_value(channel) == event.value) {
                return;
            }
            channel = number_from(event.value, std::numeric_limits<float>::max());
        } else {
            return;
        }
        if (scene::set_material_property(document, object.id, property, value)) {
            change(std::move(document), current_.selection);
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

    void edit_material_texture(scene::MaterialProperty property) {
        const int index = selection_index();
        if (index < 0 || !scene::material_property_available(current_.document.objects[index], property)) {
            return;
        }
        const auto &object = current_.document.objects[index];
        const auto operation = workspace_.material_texture_menu(object, property);
        using TextureAction = Workspace::MaterialTextureAction;
        std::filesystem::path source;
        if (operation == TextureAction::Choose) {
            source = window_.select_material_texture();
            if (source.empty()) {
                return;
            }
        } else if (operation == TextureAction::None) {
            return;
        }
        auto document = current_.document;
        const bool changed = operation == TextureAction::Reset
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
        redraw_ = true;
    }

    void dispatch(const Event &event) {
        finish_move(false);
        switch (event.action) {
            case Action::Open: workspace_.show_open_menu(); break;
            case Action::AddMenu: workspace_.show_add_menu(); break;
            case Action::LayoutMenu: workspace_.show_layout_menu(); break;
            case Action::ViewModeMenu: workspace_.show_view_picker(); break;
            case Action::ToggleViewportFocus: workspace_.toggle_viewport_focus(); redraw_ = true; break;
            case Action::SearchOutliner: workspace_.search_outliner(); break;
            case Action::SaveWorkspaceLayout:
                preferences_.workspace = workspace_.layout_preferences();
                save_preferences();
                redraw_ = true;
                break;
            case Action::FrameSelection: frame_selection(); break;
            case Action::ToggleObjectVisibility: toggle_object_visibility(event.index); break;
            case Action::ShowAllObjects: change_viewport_visibility({}, false); break;
            case Action::OpenFile:
                if (const auto path = window_.select_scene(); !path.empty() &&
                    (scene::is_project(path) ? finish_before_project_change() : finish_before_leaving())) {
                    open(path);
                }
                break;
            case Action::NewScene:
                if (finish_before_leaving()) {
                    auto document = SceneDocument{};
                    document.camera = current_.document.camera;
                    establish(std::move(document), L"Untitled", {}, {});
                }
                break;
            case Action::OpenLab:
                if (finish_before_project_change()) {
                    open(lab_path());
                }
                break;
            case Action::ProjectScenes: workspace_.show_project_scenes(project_, active_scene_, event.index != 0); break;
            case Action::ShowOutliner: workspace_.show_asset_browser(false); break;
            case Action::ShowAssets: workspace_.toggle_asset_browser(); redraw_ = true; break;
            case Action::ToggleOutputLog: workspace_.toggle_output_log(); redraw_ = true; break;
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
                if (event.index >= 0 && static_cast<std::size_t>(event.index) < project_.scenes.size() &&
                    finish_before_leaving()) {
                    open(project_.scenes[event.index]);
                }
                break;
            case Action::Save: save(false); break;
            case Action::SaveAs: save(true); break;
            case Action::SaveProject: save_project(); break;
            case Action::Close: closed_ = finish_before_project_change(); break;
            case Action::Undo: restore(undo_, redo_); break;
            case Action::Redo: restore(redo_, undo_); break;
            case Action::SelectTool:
            case Action::MoveTool:
                move_tool_ = event.action == Action::MoveTool;
                workspace_.set_status({});
                sync_view();
                SetFocus(window_.viewport());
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
                } else if (event.index >= 0 && static_cast<std::size_t>(event.index) < current_.document.objects.size()) {
                    select({current_.document.objects[event.index].id});
                }
                break;
            case Action::CommitField:
                if (cancel_field_ != event.index) {
                    try {
                        if (event.material_property != 0) {
                            edit_optical_material(event);
                        } else {
                            change_field(static_cast<unsigned>(event.index), event.value);
                        }
                    } catch (...) {
                        sync_inspector();
                        throw;
                    }
                } else {
                    sync_inspector();
                }
                cancel_field_ = -1;
                break;
            case Action::CancelField: cancel_field_ = event.index; break;
            case Action::OpenColor:
                if (const int index = selection_index(); index >= 0 &&
                    scene::has_geometry(current_.document.objects[index].shape)) {
                    auto document = current_.document;
                    const auto &object = document.objects[index];
                    if (const auto chosen = workspace_.pick_color(object.material.base_color);
                        chosen && scene::set_material_property(document, object.id, scene::MaterialProperty::BaseColor, *chosen)) {
                        change(std::move(document), current_.selection);
                    }
                }
                break;
            case Action::EditMaterial: workspace_.show_panel(Workspace::Panel::Material); break;
            case Action::MaterialSurface: workspace_.show_material_page(Workspace::MaterialPage::Surface); break;
            case Action::MaterialOptics: workspace_.show_material_page(Workspace::MaterialPage::Optics); break;
            case Action::MaterialTextures: workspace_.show_material_page(Workspace::MaterialPage::Textures); break;
            case Action::ResetMaterial: reset_material(); break;
            case Action::ToggleOpticalValue:
                if (const int index = selection_index(); index >= 0 && scene::has_geometry(current_.document.objects[index].shape) &&
                    event.index == static_cast<int>(scene::MaterialProperty::Unlit)) {
                    auto document = current_.document;
                    const auto &object = document.objects[index];
                    if (scene::set_material_property(document, object.id, scene::MaterialProperty::Unlit, !object.material.unlit)) {
                        change(std::move(document), current_.selection);
                    }
                }
                break;
            case Action::ToggleMaterialSidedness:
                if (const int index = selection_index(); index >= 0 && current_.document.objects[index].shape == Shape::Mesh) {
                    auto document = current_.document;
                    const auto &object = document.objects[index];
                    if (scene::set_material_property(document, object.id, scene::MaterialProperty::DoubleSided,
                                                     !object.material.double_sided)) {
                        change(std::move(document), current_.selection);
                    }
                }
                break;
            case Action::MaterialBaseColorTexture:
            case Action::MaterialMetallicRoughnessTexture:
            case Action::MaterialNormalTexture:
            case Action::MaterialOcclusionTexture:
            case Action::MaterialEmissiveTexture:
                edit_material_texture(static_cast<scene::MaterialProperty>(event.index));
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
                settings_window_.show(window_.handle(), preferences_, [this](EditorPreferences preferences) {
                    preferences.workspace = preferences_.workspace;
                    preferences_ = preferences;
                    apply_editor_preferences();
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
            case Action::CancelExposure:
                cancel_exposure_ = true;
                break;
            case Action::CommitExposure:
                if (std::exchange(cancel_exposure_, false)) {
                    sync_view();
                    break;
                }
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
                redraw_ = true;
                break;
        }
    }

    void handle_keys() {
        for (unsigned index = 0; index < std::min(viewport_outputs.size(), std::size_t{9}); ++index) {
            if (window_.take_key('1' + index)) {
                dispatch({Action::SetOutput, static_cast<int>(viewport_outputs[index])});
            }
        }
        constexpr std::pair<unsigned, Action> bindings[] = {
            {'V', Action::SelectTool}, {'G', Action::MoveTool}, {'F', Action::FrameSelection},
            {VK_DELETE, Action::DeleteObject}, {VK_F5, Action::Bookmark},
            {VK_HOME, Action::RestoreCamera}, {VK_END, Action::ResetCamera}
        };
        for (const auto &[key, action] : bindings) {
            if (window_.take_key(key)) {
                dispatch({action});
            }
        }
        if (window_.take_key('H') && selection_index() != no_selection) {
            dispatch({Action::ToggleObjectVisibility, selection_index()});
        }
        if (window_.take_key(VK_ESCAPE)) {
            finish_move(true);
        }
    }

    bool update_camera(float seconds) {
        const auto mouse = window_.take_mouse_delta();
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
        const auto x = static_cast<float>(event.point.x);
        const auto y = static_cast<float>(event.point.y);
        const auto width = static_cast<float>(size.cx);
        const auto height = static_cast<float>(size.cy);
        if (event.phase == PointerPhase::Cancel) {
            finish_move(true);
        } else if (event.phase == PointerPhase::Press) {
            if (frame_.output == Output::ShadowMap) {
                workspace_.set_status(L"The shadow map uses the light's view. Select objects in the Outliner.");
                return;
            }
            select({pick_object(viewport_scene_.document(current_.document), camera_, x, y, width, height)});
            if (const int index = selection_index(); move_tool_ && index >= 0) {
                const scene::SceneTransforms transforms(current_.document);
                const auto position = transforms.position(index);
                if (auto start = ground_point(camera_, x, y, width, height, position.y)) {
                    move_ = Move{current_, *start, position, position};
                }
            }
        } else if (move_) {
            if (auto point = ground_point(camera_, x, y, width, height, move_->object_start.y)) {
                const auto &start = move_->object_start;
                const auto &ground = move_->ground_start;
                const XMFLOAT3 next{start.x + point->x - ground.x, start.y, start.z + point->z - ground.z};
                const auto &last = move_->last_position;
                if (std::abs(next.x - last.x) + std::abs(next.z - last.z) > 0.0001f) {
                    try {
                        auto document = current_.document;
                        scene::set_world_position(document, current_.selection.id, next);
                        publish_scene(document, renderer::frame_needs_ray_scene(frame_));
                        current_.document = std::move(document);
                        move_->last_position = next;
                        move_->changed = std::abs(next.x - start.x) + std::abs(next.z - start.z) > 0.0001f;
                        const int index = selection_index();
                        sync_outline(index);
                        workspace_.update_drag(current_.document.objects[index].position, dirty());
                        redraw_ = true;
                    } catch (const std::exception &error) {
                        workspace_.set_status(wide(error.what()));
                    }
                }
            }
            if (event.phase == PointerPhase::Release) {
                finish_move(false);
            }
        }
    }

    void finish_move(bool cancel) {
        if (!move_) {
            return;
        }
        auto move = std::move(*move_);
        move_.reset();
        if (cancel) {
            current_ = std::move(move.before);
            publish_scene(current_.document, renderer::frame_needs_ray_scene(frame_));
        } else if (move.changed) {
            remember(std::move(move.before));
        }
        sync_document();
    }

    std::filesystem::path assets_;
    platform::Window window_;
    Workspace workspace_;
    graphics::Device graphics_;
    Renderer renderer_;
    Edit current_;
    std::deque<Edit> undo_, redo_;
    std::optional<Move> move_;
    std::optional<Bounds> selection_bounds_;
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
    EditorSettingsWindow settings_window_;
    std::filesystem::path preferences_path_;
    int cancel_field_ = -1;
    bool move_tool_ = false;
    bool redraw_ = true;
    bool closed_ = false;
    bool no_ao_override_ = false;
    bool cancel_exposure_ = false;
};

} // namespace

void run(const std::filesystem::path &assets, const std::filesystem::path &scene, bool warp, bool validation,
         bool ambient_occlusion) {
    Editor(assets, scene, warp, validation, ambient_occlusion).run();
}

} // namespace tajs::editor
