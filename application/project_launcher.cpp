#include "application/project_launcher.h"

#include "editor/native_ui_host.h"
#include "editor/recent_projects.h"
#include "editor/scene_tools.h"
#include "editor/ui_theme.h"
#include "engine/core/log.h"
#include "engine/platform/window.h"
#include "engine/project/native_project.h"
#include "engine/ui/controls/collection.h"
#include "engine/ui/controls/interactions.h"
#include "engine/ui/software_compositor.h"
#include "engine/ui/text_layout.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <utility>

namespace tajs::application {
namespace {
using editor::editor_theme;
constexpr std::string_view  recent_list = "launcher.recent";
constexpr std::string_view  browse_button = "launcher.browse";
constexpr std::wstring_view folder_icon = L"\uE8B7";
constexpr float             margin = 24.F;
constexpr float             row_height = 62.F;
constexpr float             button_height = 36.F;

enum class Command { None, Browse, Create, Open, Forget, Close };

void add_label(ui::Widget& parent, std::string id, ui::Rect bounds, std::wstring text, float size, ui::Color color, bool semibold = false,
               ui::TextOverflow overflow = ui::TextOverflow::Ellipsis) {
    auto label = ui::control_widget(std::move(id), ui::Role::Label, bounds, std::move(text));
    label.on_paint = [size, color, semibold, overflow](ui::Widget const& self, ui::DrawList& out) {
        out.text(self.bounds, self.label, size, color, semibold, ui::Font::Interface, overflow);
    };
    parent.add(std::move(label));
}

class Launcher {
public:
    Launcher() {
        host_.window.set_quit_on_destroy(false);
        host_.window.title(L"TajsEngine Projects");
        host_.window.center_compact({.cx = 728, .cy = 476});
        try {
            reload();
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "launcher", "Could not load recent projects: {}", error.what());
            error_ = L"Could not load recent projects. " + editor::wide(error.what());
        }
        focus_selection_ = true;
        arrange();
        host_.bind_ui([this]() -> ui::Tree& { return tree_; }, [this](ui::InputEvent const& event) { return input(event); }, {}, {},
                      [this](UINT message, WPARAM, LPARAM) { return on_message(message); });
    }

    std::filesystem::path run() {
        host_.window.show();
        while (host_.window.poll()) {
            if (paint_error_) {
                std::rethrow_exception(paint_error_);
            }
            auto const command = std::exchange(pending_, Command::None);
            if (command == Command::Close) {
                break;
            }
            if (command != Command::None) {
                execute(command);
                if (!project_.empty()) {
                    break;
                }
                continue;
            }
            if (host_.window.presentable() && ui::has(tree_.dirty(), ui::Dirty::Present)) {
                InvalidateRect(host_.window.handle(), nullptr, FALSE);
                continue;
            }
            platform::Window::wait_for_events();
        }
        return std::move(project_);
    }

private:
    void queue(Command command) {
        if (pending_ == Command::None || command == Command::Close) {
            pending_ = command;
        }
    }

    void reload() {
        recent_ = editor::recent_projects();
        selection_ = recent_.empty() ? 0 : std::min(selection_, recent_.size() - 1);
        reveal_selection_ = true;
    }

    void select(std::size_t index) {
        selection_ = index;
        tree_.invalidate(ui::Dirty::Layout);
    }

    void open(std::filesystem::path const& path) {
        if (!path.empty()) {
            scene::NativeProject const project(path);
            project_ = project.path();
        }
    }

    void execute(Command command) {
        error_.clear();
        auto const owner = host_.window.handle();
        try {
            switch (command) {
                case Command::Browse:
                    open(platform::select_project_descriptor(owner, false));
                    break;
                case Command::Create: {
                    auto const path = platform::select_project_descriptor(owner, true, L"Project.tproject");
                    if (path.empty()) {
                        break;
                    }
                    if (std::filesystem::exists(path)) {
                        throw std::invalid_argument("A project already uses this file name. Choose a new project file.");
                    }
                    scene::create_native_scene_project(path, editor::utf8(path.stem().native()));
                    open(path);
                    break;
                }
                case Command::Open:
                    if (!recent_.empty()) {
                        open(recent_[selection_].path);
                    }
                    break;
                case Command::Forget:
                    if (!recent_.empty()) {
                        editor::forget_project(recent_[selection_].path);
                        reload();
                        focus_selection_ = true;
                    }
                    break;
                case Command::None:
                case Command::Close:
                    break;
            }
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "launcher", "Project action failed: {}", error.what());
            error_ = editor::wide(error.what());
        }
        tree_.invalidate(ui::Dirty::Layout);
        InvalidateRect(owner, nullptr, FALSE);
    }

    void add_button(ui::Widget& root, std::string id, ui::Rect bounds, std::wstring label, Command command, ui::ButtonStyle style = {},
                    bool enabled = true) {
        auto button = ui::control_widget(std::move(id), ui::Role::Button, bounds, std::move(label));
        button.enabled = enabled;
        ui::style_button(button, editor_theme, style);
        ui::bind_button(button, [this, command] { queue(command); });
        if (command == Command::Forget) {
            button.semantics.help = L"Remove this entry from Recent projects.";
        }
        root.add(std::move(button));
    }

    void add_recent_projects(ui::Widget& root, ui::Rect area) {
        auto panel = ui::control_widget("launcher.project-panel", ui::Role::None, area);
        panel.on_paint = [](ui::Widget const& self, ui::DrawList& out) {
            out.rectangle(self.bounds, editor_theme.panel, editor_theme.panel_radius, editor_theme.border);
        };
        panel.clip_children = true;
        if (recent_.empty()) {
            auto const center = area.height * .5F;
            // The symbol font centers its glyph within this box.
            auto icon = ui::control_widget({}, ui::Role::None, {0.F, center - 54.F, area.width, 40.F});
            icon.on_paint = [](ui::Widget const& self, ui::DrawList& out) {
                out.text(self.bounds, folder_icon, 28.F, editor_theme.accent, false, ui::Font::Symbol);
            };
            panel.add(std::move(icon));
            auto center_label = [&](std::string id, std::wstring text, float y, float size, ui::Color color, bool semibold) {
                auto const width = std::min(area.width - 16.F, std::ceil(ui::measure_text(text, area.width, size, semibold).width) + 2.F);
                add_label(panel, std::move(id), {(area.width - width) * .5F, y, width, 24.F}, std::move(text), size, color, semibold);
            };
            center_label("launcher.empty", L"No recent projects", center - 6.F, 19.F, editor_theme.text, true);
            center_label("launcher.empty-help", L"Open or create a project to see it here.", center + 22.F, 14.F, editor_theme.muted,
                         false);
            root.add(std::move(panel));
            return;
        }

        constexpr float                 inset = 8.F;
        auto const                      height = area.height - 2.F * inset;
        std::vector<ui::CollectionItem> items;
        items.reserve(recent_.size());
        for (auto const& entry : recent_) {
            auto name = entry.name.empty() ? entry.path.stem().wstring() : entry.name;
            items.push_back({.id = "launcher.project:" + editor::utf8(entry.path.native()), .label = std::move(name), .parent = {}});
        }
        collection_.update(std::move(items), 1U, row_height, height, scroll_);
        if (std::exchange(reveal_selection_, false)) {
            scroll_ = collection_.reveal(selection_, scroll_);
        }

        auto const width = area.width - 2.F * inset - (collection_.extent() > height ? 14.F : 0.F);
        auto       list = ui::control_widget(std::string(recent_list), ui::Role::List, {inset, inset, width, height}, L"Recent projects");
        list.semantics.selection = ui::SelectionSemantics{.selected = {collection_.items()[selection_].id}, .required = true};
        for (std::size_t index = 0; index < recent_.size(); ++index) {
            auto const& item = collection_.items()[index];
            auto        row = ui::control_widget(item.id, ui::Role::ListItem,
                                                 {0.F, static_cast<float>(index) * row_height, width, row_height - 4.F}, item.label);
            row.semantics.help = recent_[index].path.native();
            row.tab_stop = index == selection_;
            row.on_paint = [current = index == selection_](ui::Widget const& self, ui::DrawList& out) {
                auto const b = self.bounds;
                if (current || self.hovered || self.focused) {
                    auto const fill = current ? editor_theme.selection : editor_theme.field;
                    auto const stroke = self.focused ? editor_theme.focus : editor_theme.border;
                    out.rectangle(b, fill, editor_theme.control_radius, stroke);
                }
                ui::Rect const icon{b.x + 10.F, b.y + 10.F, 38.F, b.height - 20.F};
                out.rectangle(icon, editor_theme.chrome, editor_theme.control_radius);
                out.text(icon, folder_icon, 17.F, editor_theme.accent, false, ui::Font::Symbol);
                out.text({b.x + 60.F, b.y + 8.F, b.width - 72.F, 22.F}, self.label, 15.F, editor_theme.text, true, ui::Font::Interface,
                         ui::TextOverflow::Ellipsis);
                out.text({b.x + 60.F, b.y + 30.F, b.width - 72.F, 18.F}, self.semantics.help, 12.F, editor_theme.muted, false,
                         ui::Font::Interface, ui::TextOverflow::Ellipsis);
            };
            auto activate = [this, index](ui::InputEvent const&) {
                select(index);
                queue(Command::Open);
            };
            ui::bind_clickable(
                row,
                [this, index, activate](ui::InputEvent const& event) {
                    if (event.type == ui::InputType::KeyDown && event.key != VK_SPACE) {
                        activate(event);
                    } else {
                        select(index);
                    }
                },
                {.activate_on_press = true}, activate);
            ui::bind_selection_item(
                row, list.id, index == selection_,
                [this, index](ui::Action) {
                    select(index);
                    reveal_selection_ = true;
                    return true;
                },
                false);
            list.add(std::move(row));
        }
        controls_.layout_scroll_content(list, scroll_, collection_.extent());
        ui::bind_collection_navigation(list, tree_, collection_, [this](std::size_t index, ui::InputEvent const&) {
            select(index);
            tree_.focus(collection_.items()[index].id);
        });
        list.tab_stop = false;
        panel.add(std::move(list));
        controls_.add_scrollbar(panel, "launcher.scroll", {area.width - 18.F, inset, 10.F, height}, scroll_, collection_.extent());
        root.add(std::move(panel));
    }

    void arrange() {
        if (!ui::has(tree_.dirty(), ui::Dirty::Layout)) {
            return;
        }
        auto const size = host_.client().dips();
        auto const width = size.width - 2.F * margin;
        auto const content_bottom = size.height - margin - (recent_.empty() ? 0.F : button_height + 16.F);
        auto const footer = size.height - margin - button_height;
        auto       root = ui::control_widget("launcher", ui::Role::Window, {}, L"TajsEngine Projects");
        add_label(root, "launcher.title", {margin, 18.F, width, 42.F}, L"Projects", 32.F, editor_theme.text, true);
        add_button(root, std::string(browse_button), {size.width - margin - 222.F, 22.F, 98.F, button_height}, L"Browse…", Command::Browse);
        add_button(root, "launcher.create", {size.width - margin - 116.F, 22.F, 116.F, button_height}, L"New project…", Command::Create,
                   {.active = recent_.empty()});
        add_label(root, "launcher.recent-title", {margin, 77.F, width, 23.F}, L"Recent projects", 15.F, editor_theme.text, true);

        float error_height = 0.F;
        if (!error_.empty() && width > 24.F) {
            error_height = std::min(78.F, std::ceil(ui::measure_text(error_, width - 24.F, 13.F).height) + 18.F);
        }
        add_recent_projects(root, {margin, 108.F, width, content_bottom - 108.F - (error_height > 0.F ? error_height + 12.F : 0.F)});
        if (error_height > 0.F) {
            auto error =
                ui::control_widget("launcher.error", ui::Role::Panel, {margin, content_bottom - error_height, width, error_height});
            error.on_paint = [](ui::Widget const& self, ui::DrawList& out) {
                out.rectangle(self.bounds, editor_theme.chrome, editor_theme.control_radius, editor_theme.warning);
            };
            add_label(error, "launcher.error-message", {12.F, 9.F, width - 24.F, error_height - 18.F}, error_, 13.F, editor_theme.warning,
                      false, ui::TextOverflow::Wrap);
            root.add(std::move(error));
        }
        if (!recent_.empty()) {
            add_button(root, "launcher.forget", {margin, footer, 116.F, button_height}, L"Remove from list", Command::Forget,
                       {.quiet = true});
            add_button(root, "launcher.open", {size.width - margin - 108.F, footer, 108.F, button_height}, L"Open project", Command::Open,
                       {.active = true});
        }

        tree_.replace(std::move(root));
        tree_.arrange({0.F, 0.F, size.width, size.height});
        if (std::exchange(focus_selection_, false)) {
            tree_.focus(recent_.empty() ? browse_button : std::string_view(collection_.items()[selection_].id));
        }
    }

    bool input(ui::InputEvent const& event) {
        if (event.type == ui::InputType::KeyDown && event.key == VK_ESCAPE) {
            queue(Command::Close);
            return true;
        }
        arrange();
        bool const handled = tree_.dispatch(event);
        if (ui::has(tree_.dirty(), ui::Dirty::Present)) {
            InvalidateRect(host_.window.handle(), nullptr, FALSE);
        }
        return handled;
    }

    std::optional<LRESULT> on_message(UINT message) {
        auto const window = host_.window.handle();
        if (message == WM_CLOSE) {
            queue(Command::Close);
            return 0;
        }
        if (message == WM_SIZE) {
            tree_.invalidate(ui::Dirty::Layout);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (message != WM_PAINT) {
            return std::nullopt;
        }

        PAINTSTRUCT paint{};
        auto const  dc = BeginPaint(window, &paint);
        bool        painted = true;
        try {
            auto const [pixels, dpi] = host_.client();
            if (dc && pixels.cx > 0 && pixels.cy > 0 && !paint_error_) {
                arrange();
                draw_.clear();
                tree_.draw(draw_);
                painted = compositor_.paint(dc, {0, 0, pixels.cx, pixels.cy}, dpi, draw_, editor_theme.canvas);
                host_.publish_ui(tree_);
                tree_.clear_dirty(ui::Dirty::Paint | ui::Dirty::Present);
            }
        } catch (...) {
            paint_error_ = std::current_exception();
        }
        EndPaint(window, &paint);
        if (!painted) {
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    }

    std::vector<editor::RecentProject> recent_;
    std::size_t                        selection_ = 0;
    float                              scroll_ = 0.F;
    bool                               reveal_selection_ = false;
    bool                               focus_selection_ = false;
    std::wstring                       error_;
    std::filesystem::path              project_;
    std::exception_ptr                 paint_error_;
    Command                            pending_ = Command::None;
    ui::Tree                           tree_;
    ui::CollectionView                 collection_;
    ui::Controls controls_{tree_, editor_theme, [this](bool layout) { tree_.invalidate(layout ? ui::Dirty::Layout : ui::Dirty::Paint); }};
    ui::DrawList draw_;
    ui::SoftwareCompositor compositor_;
    editor::NativeUiHost   host_{nullptr};
};

constexpr WORD       startup_status = 1001;
constexpr std::array startup_controls{
    platform::DialogControl{platform::DialogControlClass::Static, startup_status, SS_LEFT, 13, 20, 210, 16, L""},
};

INT_PTR CALLBACK startup_proc(HWND, UINT, WPARAM, LPARAM) { return FALSE; }
} // namespace

std::filesystem::path select_project() { return Launcher().run(); }

EditorStartupWindow::EditorStartupWindow() {
    auto const layout = platform::dialog_template(L"Starting TajsEngine", 0, 236, 56, startup_controls);
    window_ = CreateDialogIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<DLGTEMPLATE const*>(layout.data()), nullptr,
                                         startup_proc, 0);
}

EditorStartupWindow::~EditorStartupWindow() { close(); }

void EditorStartupWindow::show_stage(wchar_t const* stage) {
    if (window_) {
        SetDlgItemTextW(window_, startup_status, stage);
        ShowWindow(window_, SW_SHOWNORMAL);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    }
}

void EditorStartupWindow::close() {
    if (window_) {
        DestroyWindow(window_);
        window_ = nullptr;
    }
}
} // namespace tajs::application
