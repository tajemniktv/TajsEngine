#include "editor/editor.h"

#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "editor/workspace.h"
#include "engine/platform/png.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <deque>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
using namespace renderer;
using namespace DirectX;
using platform::PointerPhase;

struct Edit {
    SceneDocument document;
    int selection = no_selection;
    std::uint64_t revision = 0;
};

struct Move {
    Edit before;
    XMFLOAT3 ground_start;
    XMFLOAT3 object_start;
    bool changed = false;
};

float number_from(std::wstring_view text) {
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
    if (error != std::errc{} || parsed != last || !std::isfinite(result) || std::abs(result) > 10'000) {
        throw std::runtime_error("Enter a number between -10,000 and 10,000.");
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

class Editor {
public:
    Editor(const std::filesystem::path &assets, const std::filesystem::path &scene, bool warp, bool validation,
           bool ambient_occlusion)
        : assets_(assets), window_(nullptr), workspace_(window_), graphics_(window_.viewport(), warp, validation),
          renderer_(graphics_, assets_), no_ao_override_(!ambient_occlusion) {
        std::wstring preference_issue;
        try {
            preferences_path_ = render_preferences_path();
            preferences_ = load_render_preferences(preferences_path_);
        } catch (const std::exception &error) {
            preference_issue = L"Using default render settings. " + wide(error.what());
        }
        copy_preferences_to_frame();
        open(scene.empty() ? assets_ / L"courtyard.scene" : scene, !scene.empty());
        if (!preference_issue.empty()) {
            workspace_.set_status(std::move(preference_issue));
        }
    }

    void run() {
        window_.show();
        auto previous_tick = std::chrono::steady_clock::now();
        while (!closed_ && window_.poll()) {
            const auto tick = std::chrono::steady_clock::now();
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
                        workspace_.set_status(wide(error.what()));
                    }
                }
            }
            if (closed_) {
                break;
            }
            handle_keys();
            const SIZE size = window_.viewport_size();
            for (const auto &event : window_.take_pointer_events()) {
                handle_pointer(event, size);
            }
            const bool moving_camera = update_camera(elapsed);
            const bool window_redraw = window_.take_redraw();
            redraw_ = redraw_ || moving_camera || window_redraw;
            if (size.cx <= 0 || size.cy <= 0 || !redraw_) {
                WaitMessage();
                continue;
            }
            renderer_.resize(static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
            std::optional<Bounds> outline;
            if (current_.selection >= 0) {
                outline = object_bounds(current_.document.objects[current_.selection]);
            }
            renderer_.draw(camera_, frame_, outline ? &*outline : nullptr);
            workspace_.set_timings(renderer_.timings());
            redraw_ = false;
        }
    }

private:
    void open(const std::filesystem::path &path, bool editable) {
        auto document = read_scene(path);
        const auto name = editable ? path.stem().wstring() : path.stem() == L"fixture" ? L"Shadow fixture" : L"Courtyard";
        establish(std::move(document), name, editable ? path : std::filesystem::path{});
    }

    void establish(SceneDocument document, std::wstring name, std::filesystem::path destination) {
        renderer_.set_scene(build_scene(document), frame_.technique == Technique::RayTraced);
        current_ = {std::move(document), no_selection, next_revision_++};
        undo_.clear();
        redo_.clear();
        move_.reset();
        saved_revision_ = current_.revision;
        name_ = std::move(name);
        path_ = std::move(destination);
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
        save_scene_file(destination, current_.document);
        path_ = std::move(destination);
        name_ = path_.stem().wstring();
        saved_revision_ = current_.revision;
        workspace_.set_status(L"Saved " + path_.filename().wstring());
        sync_view();
        return true;
    }

    void sync_view() {
        workspace_.set_view(name_, dirty(), move_tool_, !undo_.empty(), !redo_.empty(), frame_, preferences_.gpu_timings);
        redraw_ = true;
    }

    void copy_preferences_to_frame() {
        frame_.technique = static_cast<Technique>(preferences_.shadow_technique);
        frame_.ambient_occlusion = preferences_.ambient_occlusion && !no_ao_override_;
        frame_.screen_reflections = preferences_.screen_reflections;
        frame_.exposure_ev = preferences_.exposure_ev;
    }

    void apply_preferences() {
        if (frame_.technique != Technique::RayTraced &&
            preferences_.shadow_technique == static_cast<unsigned>(Technique::RayTraced)) {
            try {
                renderer_.set_scene(build_scene(current_.document), true);
            } catch (...) {
                preferences_.shadow_technique = static_cast<unsigned>(frame_.technique);
                sync_view();
                throw;
            }
        }
        copy_preferences_to_frame();
        sync_view();
        workspace_.set_status({});
        try {
            if (preferences_path_.empty()) {
                preferences_path_ = render_preferences_path();
            }
            save_render_preferences(preferences_path_, preferences_);
        } catch (const std::exception &error) {
            workspace_.set_status(L"Applied for this session. " + wide(error.what()));
        }
    }

    void sync_document() {
        workspace_.set_scene(current_.document);
        workspace_.set_inspector(current_.document, current_.selection);
        sync_view();
    }

    void select(int index) {
        current_.selection = index;
        workspace_.set_inspector(current_.document, index);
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

    void change(SceneDocument document, int selection) {
        auto scene = build_scene(document);
        renderer_.set_scene(scene, frame_.technique == Technique::RayTraced);
        remember(std::move(current_));
        current_ = {std::move(document), selection, current_.revision};
        workspace_.set_status({});
        sync_document();
    }

    void restore(std::deque<Edit> &from, std::deque<Edit> &to) {
        finish_move(false);
        if (from.empty()) {
            return;
        }
        renderer_.set_scene(build_scene(from.back().document), frame_.technique == Technique::RayTraced);
        to.push_back(std::move(current_));
        current_ = std::move(from.back());
        from.pop_back();
        workspace_.set_status({});
        sync_document();
    }

    void change_field(unsigned field, const std::wstring &value) {
        const int selection = current_.selection;
        if (selection == no_selection) {
            return;
        }
        auto document = current_.document;
        if (field == static_cast<unsigned>(Field::Name) && selection >= 0) {
            auto &name = document.objects[selection].name;
            const auto updated = utf8(value);
            if (name == updated) {
                return;
            }
            name = updated;
            change(std::move(document), selection);
            return;
        }
        const unsigned first_axis = static_cast<unsigned>(Field::X);
        const unsigned first_size = static_cast<unsigned>(Field::Width);
        const unsigned roughness = static_cast<unsigned>(Field::Roughness);
        if (field < first_axis || field >= static_cast<unsigned>(Field::Count) ||
            (selection == light_selection && field >= first_size)) {
            return;
        }
        const bool material_field = field >= roughness;
        const bool dimension = field >= first_size && !material_field;
        float *component = nullptr;
        if (material_field) {
            auto &material = document.objects[selection].material;
            component = field == roughness ? &material.roughness : &material.metallic;
        } else if (dimension) {
            component = &axis(document.objects[selection].size, field - first_size);
        } else {
            auto &position = selection == light_selection ? document.direction_to_light : document.objects[selection].position;
            component = &axis(position, field - first_axis);
        }
        if (displayed_value(*component) == value) {
            return;
        }
        const float updated = number_from(value);
        if (dimension && updated <= 0) {
            throw std::runtime_error("Dimensions must be greater than zero.");
        }
        if (material_field && (updated < 0 || updated > 1)) {
            throw std::runtime_error("Roughness and metallic must be between 0 and 1.");
        }
        if (*component == updated) {
            return;
        }
        *component = updated;
        if (selection == light_selection &&
            XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&document.direction_to_light))) < 0.000001f) {
            throw std::runtime_error("The light needs a nonzero direction.");
        }
        change(std::move(document), selection);
    }

    static std::wstring displayed_value(float value) {
        return std::format(L"{:.6g}", value);
    }

    void add(Shape shape) {
        auto document = current_.document;
        SceneObject object;
        object.shape = shape;
        object.size = shape == Shape::Box ? XMFLOAT3{1, 1, 1} : XMFLOAT3{0.5f, 1.8f, 0.5f};
        XMFLOAT3 in_front;
        XMStoreFloat3(&in_front, XMLoadFloat3(&camera_.position) + camera_.forward() * 5);
        object.position = {in_front.x, std::max(shape == Shape::Box ? 0.5f : 0.0f, in_front.y),
                           in_front.z};
        document.objects.push_back(std::move(object));
        const auto index = static_cast<int>(document.objects.size() - 1);
        change(std::move(document), index);
    }

    void remove_selection() {
        if (current_.selection < 0) {
            return;
        }
        auto document = current_.document;
        document.objects.erase(document.objects.begin() + current_.selection);
        change(std::move(document), no_selection);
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
            case Action::OpenFile:
                if (const auto path = window_.select_scene(); !path.empty() && finish_before_leaving()) {
                    open(path, true);
                }
                break;
            case Action::NewScene:
                if (finish_before_leaving()) {
                    auto document = SceneDocument{};
                    document.camera = current_.document.camera;
                    establish(std::move(document), L"Untitled", {});
                }
                break;
            case Action::Courtyard:
            case Action::Fixture:
                if (finish_before_leaving()) {
                    open(assets_ / (event.action == Action::Courtyard ? L"courtyard.scene" : L"fixture.scene"), false);
                }
                break;
            case Action::Save: save(false); break;
            case Action::SaveAs: save(true); break;
            case Action::Close: closed_ = finish_before_leaving(); break;
            case Action::Undo: restore(undo_, redo_); break;
            case Action::Redo: restore(redo_, undo_); break;
            case Action::SelectTool:
            case Action::MoveTool:
                move_tool_ = event.action == Action::MoveTool;
                workspace_.set_status({});
                sync_view();
                SetFocus(window_.viewport());
                break;
            case Action::AddBox: add(Shape::Box); break;
            case Action::AddColumn: add(Shape::Column); break;
            case Action::DeleteObject: remove_selection(); break;
            case Action::SelectObject:
                if (event.index == light_selection || (event.index >= 0 &&
                    static_cast<std::size_t>(event.index) < current_.document.objects.size())) {
                    select(event.index);
                }
                break;
            case Action::CommitField:
                if (cancel_field_ != event.index) {
                    try {
                        change_field(static_cast<unsigned>(event.index), event.value);
                    } catch (...) {
                        workspace_.set_inspector(current_.document, current_.selection);
                        throw;
                    }
                } else {
                    workspace_.set_inspector(current_.document, current_.selection);
                }
                cancel_field_ = -1;
                break;
            case Action::CancelField: cancel_field_ = event.index; break;
            case Action::OpenColor:
                if (current_.selection >= 0) {
                    auto document = current_.document;
                    auto &color = document.objects[current_.selection].material.base_color;
                    if (const auto chosen = workspace_.pick_color(color)) {
                        color = *chosen;
                        change(std::move(document), current_.selection);
                    }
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
            case Action::Inspector: workspace_.show_settings(false); break;
            case Action::Settings: workspace_.show_settings(true); break;
            case Action::SetTechnique:
                if (static_cast<unsigned>(event.index) < techniques.size()) {
                    preferences_.shadow_technique = static_cast<unsigned>(event.index);
                    apply_preferences();
                }
                break;
            case Action::SetOutput:
                if (static_cast<unsigned>(event.index) < viewport_outputs.size()) {
                    frame_.output = viewport_outputs[event.index];
                    workspace_.set_status({});
                    sync_view();
                }
                break;
            case Action::ToggleOcclusion:
                preferences_.ambient_occlusion = !frame_.ambient_occlusion;
                no_ao_override_ = false;
                apply_preferences();
                break;
            case Action::ToggleReflections:
                preferences_.screen_reflections = !preferences_.screen_reflections;
                apply_preferences();
                break;
            case Action::ToggleTimings:
                preferences_.gpu_timings = !preferences_.gpu_timings;
                apply_preferences();
                break;
            case Action::ResetSettings:
                preferences_ = {};
                no_ao_override_ = false;
                apply_preferences();
                break;
            case Action::CancelExposure:
                cancel_exposure_ = true;
                break;
            case Action::CommitExposure:
                if (std::exchange(cancel_exposure_, false)) {
                    sync_view();
                    break;
                }
                if (displayed_value(preferences_.exposure_ev) != event.value) {
                    try {
                        const float exposure = number_from(event.value);
                        if (exposure < -4 || exposure > 4) {
                            throw std::runtime_error("Exposure must be between -4 and +4 EV.");
                        }
                        preferences_.exposure_ev = exposure;
                        apply_preferences();
                    } catch (...) {
                        sync_view();
                        throw;
                    }
                }
                break;
            case Action::Bookmark: bookmark_ = camera_; workspace_.set_status(L"Camera bookmarked."); break;
            case Action::RestoreCamera: camera_ = bookmark_; redraw_ = true; break;
            case Action::ResetCamera: camera_ = current_.document.camera; redraw_ = true; break;
        }
    }

    void handle_keys() {
        for (unsigned index = 0; index < viewport_outputs.size(); ++index) {
            if (window_.take_key('1' + index)) {
                dispatch({Action::SetOutput, static_cast<int>(index)});
            }
        }
        constexpr std::pair<unsigned, Action> bindings[] = {
            {'V', Action::SelectTool}, {'G', Action::MoveTool},
            {VK_DELETE, Action::DeleteObject}, {VK_F5, Action::Bookmark},
            {VK_HOME, Action::RestoreCamera}, {VK_END, Action::ResetCamera}
        };
        for (const auto &[key, action] : bindings) {
            if (window_.take_key(key)) {
                dispatch({action});
            }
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
        const float speed = (window_.down(VK_SHIFT) ? 12.0f : 4.0f) * seconds;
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
            if (frame_.output != Output::Lighting) {
                workspace_.set_status(L"Select objects in Final lighting or in the scene list.");
                return;
            }
            select(pick_object(current_.document, camera_, x, y, width, height));
            if (move_tool_ && current_.selection >= 0) {
                const auto position = current_.document.objects[current_.selection].position;
                if (auto start = ground_point(camera_, x, y, width, height, position.y)) {
                    move_ = Move{current_, *start, position};
                }
            }
        } else if (move_) {
            if (auto point = ground_point(camera_, x, y, width, height, move_->object_start.y)) {
                auto &position = current_.document.objects[current_.selection].position;
                const auto &start = move_->object_start;
                const auto &ground = move_->ground_start;
                const XMFLOAT3 next{start.x + point->x - ground.x, start.y, start.z + point->z - ground.z};
                if (std::abs(next.x - position.x) + std::abs(next.z - position.z) > 0.0001f) {
                    position = next;
                    move_->changed = std::abs(next.x - start.x) + std::abs(next.z - start.z) > 0.0001f;
                    renderer_.set_scene(build_scene(current_.document), frame_.technique == Technique::RayTraced);
                    workspace_.set_inspector(current_.document, current_.selection);
                    sync_view();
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
            renderer_.set_scene(build_scene(current_.document), frame_.technique == Technique::RayTraced);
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
    Camera camera_, bookmark_;
    std::filesystem::path path_;
    std::wstring name_;
    std::uint64_t next_revision_ = 1;
    std::uint64_t saved_revision_ = 0;
    FrameOptions frame_;
    RenderPreferences preferences_;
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
