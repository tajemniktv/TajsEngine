#include "application/project_launcher.h"

#include "editor/editor.h"
#include "editor/native_ui_host.h"
#include "editor/recent_projects.h"
#include "editor/render_preferences.h"
#include "editor/scene_tools.h"
#include "editor/ui_theme.h"
#include "editor/window_chrome.h"
#include "engine/core/log.h"
#include "engine/platform/window.h"
#include "engine/platform/window_worker.h"
#include "engine/project/native_project.h"
#include "engine/ui/controls/collection.h"
#include "engine/ui/controls/interactions.h"
#include "engine/ui/software_compositor.h"
#include "engine/ui/text_layout.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <utility>

namespace tajs::application {
namespace {
using editor::editor_theme;
using editor::window_caption_height;
constexpr std::string_view recent_list = "launcher.recent";
constexpr std::string_view browse_button = "launcher.browse";
constexpr wchar_t          folder_icon = L'\uE8B7';
constexpr float            margin = 24.F;

enum class Command { None, Browse, Create, Open, Forget, Close };

ui::TypographyProfile load_launcher_profile() {
    try {
        return editor::load_or_migrate_editor_preferences().typography_profile();
    } catch (std::exception const& error) {
        core::log_format(core::LogLevel::Warning, "launcher", "Could not read saved typography profile: {}", error.what());
        return {};
    }
}

void add_label(ui::Widget& parent, std::string id, ui::Rect bounds, std::wstring text, ui::StyleRef style, ui::Color color,
               ui::TextOverflow overflow = ui::TextOverflow::Ellipsis) {
    auto label = ui::control_widget(std::move(id), ui::Role::Label, bounds, std::move(text));
    label.text_style = style;
    label.on_paint = [style = std::move(style), color, overflow](ui::Widget const& self, ui::DrawList& out) {
        out.text(self.bounds, self.label, style, color, overflow);
    };
    parent.add(std::move(label));
}

class SoftwareWindow : public editor::NativeUiHost {
public:
    SoftwareWindow(std::wstring const& title, SIZE size, bool close_button = true) : NativeUiHost(nullptr) {
        window.set_quit_on_destroy(false);
        window.title(title);
        use_window_chrome();
        window.center_compact(size, close_button);
    }

    void bind(ui::Tree& tree, std::function<void()> arrange, platform::Window::UiHandler input, std::function<void()> close = {}) {
        auto current_tree = [&tree, arrange]() -> ui::Tree& {
            arrange();
            return tree;
        };
        bind_ui(std::move(current_tree), std::move(input), {}, {},
                [this, &tree, arrange = std::move(arrange), close = std::move(close)](UINT message, WPARAM command,
                                                                                      LPARAM) -> std::optional<LRESULT> {
                    switch (message) {
                        case WM_SYSCOMMAND:
                            // A modal drag loop on the progress window would delay its join until mouse-up.
                            if (!close && ((command & 0xfff0U) == SC_MOVE || (command & 0xfff0U) == SC_SIZE)) {
                                return 0;
                            }
                            return std::nullopt;
                        case WM_CLOSE:
                            if (close) {
                                close();
                            }
                            return 0;
                        case WM_SIZE:
                            tree.invalidate(ui::Dirty::Layout);
                            invalidate();
                            return 0;
                        case WM_PAINT:
                            paint(tree, arrange);
                            return 0;
                        default:
                            return std::nullopt;
                    }
                });
    }

    void invalidate() { InvalidateRect(window.handle(), nullptr, FALSE); }

    void repaint() {
        RedrawWindow(window.handle(), nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        check_paint();
    }

    void check_paint() const {
        if (paint_error_) {
            std::rethrow_exception(paint_error_);
        }
    }

private:
    void paint(ui::Tree& tree, std::function<void()> const& arrange) {
        auto const  hwnd = window.handle();
        PAINTSTRUCT paint{};
        auto const  dc = BeginPaint(hwnd, &paint);
        bool        painted = true;
        try {
            auto const [pixels, dpi] = client();
            if (dc && pixels.cx > 0 && pixels.cy > 0 && !paint_error_) {
                arrange();
                draw_.clear();
                tree.draw(draw_);
                painted = compositor_.paint(dc, {0, 0, pixels.cx, pixels.cy}, dpi, draw_, editor_theme.canvas);
                publish_ui(tree);
                tree.clear_dirty(ui::Dirty::Paint | ui::Dirty::Present);
            }
        } catch (...) {
            paint_error_ = std::current_exception();
        }
        EndPaint(hwnd, &paint);
        if (!painted) {
            invalidate();
        }
    }

    std::exception_ptr     paint_error_;
    ui::DrawList           draw_;
    ui::SoftwareCompositor compositor_;
};

class Launcher {
public:
    Launcher() {
        try {
            reload();
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "launcher", "Could not load recent projects: {}", error.what());
            error_ = L"Could not load recent projects. " + editor::wide(error.what());
        }
        focus_selection_ = true;
        arrange();
        host_.bind(
            tree_, [this] { arrange(); }, [this](ui::InputEvent const& event) { return input(event); }, [this] { queue(Command::Close); });
    }

    SelectedProject run() {
        host_.window.show();
        while (host_.window.poll()) {
            host_.check_paint();
            auto const command = std::exchange(pending_, Command::None);
            if (command == Command::Close) {
                break;
            }
            if (command != Command::None) {
                execute(command);
                if (!project_.path.empty()) {
                    break;
                }
                continue;
            }
            if (host_.sync_platform_typography()) {
                style_ = ui::make_shared_ui_style(editor_theme, profile_);
                controls_.set_style(style_);
                tree_.invalidate(ui::Dirty::Layout);
            }
            if (host_.window.presentable() && ui::has(tree_.dirty(), ui::Dirty::Present)) {
                host_.invalidate();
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
            auto const descriptor = scene::NativeProject::read_descriptor(path);
            auto       name = descriptor.name.empty() ? path.stem().wstring() : editor::wide(descriptor.name);
            project_ = {.path = std::filesystem::weakly_canonical(std::filesystem::absolute(path)), .name = std::move(name)};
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
                    scene::create_native_project(path, editor::utf8(path.stem().native()));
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
        host_.invalidate();
    }

    void add_button(ui::Widget& root, std::string id, ui::Rect bounds, std::wstring label, Command command, ui::ButtonStyle style = {},
                    bool enabled = true) {
        auto button = ui::control_widget(std::move(id), ui::Role::Button, bounds, std::move(label));
        button.enabled = enabled;
        ui::style_button(button, *style_, style);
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
            auto       icon = ui::control_widget({}, ui::Role::None, {0.F, center - 54.F, area.width, 40.F});
            icon.on_paint = [](ui::Widget const& self, ui::DrawList& out) {
                out.symbol(self.bounds, folder_icon, 28.F, editor_theme.accent);
            };
            panel.add(std::move(icon));
            auto center_label = [&](std::string id, std::wstring text, float y, ui::StyleRef const& text_style, ui::Color color) {
                auto const m = ui::measure_text(text, area.width, text_style, ui::TextOverflow::Clip);
                auto const width = std::min(area.width - 16.F, std::ceil(m.width) + 2.F);
                auto const height = std::max(24.F, std::ceil(m.height) + 4.F);
                add_label(panel, std::move(id), {(area.width - width) * .5F, y, width, height}, std::move(text), text_style, color);
            };
            auto const empty_title_style = style_->override_role(ui::TextRole::Title, {.em_dip = 19.F});
            center_label("launcher.empty", L"No recent projects", center - 6.F, empty_title_style, editor_theme.text);
            center_label("launcher.empty-help", L"Open or create a project to see it here.", center + 24.F,
                         style_->role(ui::TextRole::Body), editor_theme.muted);
            root.add(std::move(panel));
            return;
        }

        constexpr float                 inset = 8.F;
        auto const                      height = area.height - 2.F * inset;
        auto const                      name_style = style_->role(ui::TextRole::Heading);
        auto const                      path_style = style_->role(ui::TextRole::Caption);
        float const                     name_h = std::max(22.F, std::ceil(style_->line_height(ui::TextRole::Heading)) + 2.F);
        float const                     path_h = std::max(18.F, std::ceil(style_->line_height(ui::TextRole::Caption)) + 2.F);
        float const                     row_height = std::max(62.F, name_h + path_h + 22.F);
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
            row.text_style = name_style;
            row.on_paint = [current = index == selection_, name_style, path_style, name_h, path_h](ui::Widget const& self,
                                                                                                   ui::DrawList&     out) {
                auto const b = self.bounds;
                if (current || self.hovered || self.focused) {
                    auto const fill = current ? editor_theme.selection : editor_theme.field;
                    auto const stroke = self.focused ? editor_theme.focus : editor_theme.border;
                    out.rectangle(b, fill, editor_theme.control_radius, stroke);
                }
                ui::Rect const icon{b.x + 10.F, b.y + 10.F, 38.F, b.height - 20.F};
                out.rectangle(icon, editor_theme.chrome, editor_theme.control_radius);
                out.symbol(icon, folder_icon, 17.F, editor_theme.accent);
                out.text({b.x + 60.F, b.y + 8.F, b.width - 72.F, name_h}, self.label, name_style, editor_theme.text,
                         ui::TextOverflow::Ellipsis);
                out.text({b.x + 60.F, b.y + 8.F + name_h, b.width - 72.F, path_h}, self.semantics.help, path_style, editor_theme.muted,
                         ui::TextOverflow::Ellipsis);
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
        auto const  size = host_.client().dips();
        auto const  width = size.width - 2.F * margin;
        float const caption_h = style_->caption_height(window_caption_height);
        float const button_h = std::max(36.F, style_->control_height() + 8.F);
        auto const  content_bottom = size.height - margin - (recent_.empty() ? 0.F : button_h + 16.F);
        auto const  footer = size.height - margin - button_h;
        auto        root = ui::control_widget("launcher", ui::Role::Window, {}, L"TajsEngine Projects");
        root.style = style_;
        editor::add_window_caption(root, host_.window, size.width, L"TajsEngine Projects", *style_);
        auto const  title_style = style_->override_role(ui::TextRole::Title, {.em_dip = 32.F});
        float const title_h = std::max(42.F, std::ceil(ui::role_line_height(title_style)) + 4.F);
        add_label(root, "launcher.title", {margin, caption_h + 18.F, width, title_h}, L"Projects", title_style, editor_theme.text);
        auto const btn_w = [&](std::wstring_view text, float floor_w) {
            return std::max(floor_w,
                            std::ceil(ui::measure_text(text, 500.F, style_->role(ui::TextRole::Control), ui::TextOverflow::Clip).width) +
                                style_->field_inset_x() * 4.F);
        };
        float const create_w = btn_w(L"New project…", 116.F);
        float const browse_w = btn_w(L"Browse…", 98.F);
        add_button(root, std::string(browse_button),
                   {size.width - margin - create_w - browse_w - 8.F, caption_h + 22.F, browse_w, button_h}, L"Browse…", Command::Browse);
        add_button(root, "launcher.create", {size.width - margin - create_w, caption_h + 22.F, create_w, button_h}, L"New project…",
                   Command::Create, {.active = recent_.empty()});
        float const recent_title_y = caption_h + std::max(77.F, 18.F + title_h + 17.F);
        float const recent_title_h = std::max(23.F, std::ceil(style_->line_height(ui::TextRole::Heading)) + 4.F);
        add_label(root, "launcher.recent-title", {margin, recent_title_y, width, recent_title_h}, L"Recent projects",
                  style_->role(ui::TextRole::Heading), editor_theme.text);

        float error_height = 0.F;
        if (!error_.empty() && width > 24.F) {
            error_height =
                std::min(96.F, std::ceil(ui::measure_text(error_, width - 24.F, style_->role(ui::TextRole::Control)).height) + 18.F);
        }
        float const list_top = recent_title_y + recent_title_h + 8.F;
        add_recent_projects(
            root, {margin, list_top, width, std::max(0.F, content_bottom - list_top - (error_height > 0.F ? error_height + 12.F : 0.F))});
        if (error_height > 0.F) {
            auto error =
                ui::control_widget("launcher.error", ui::Role::Panel, {margin, content_bottom - error_height, width, error_height});
            error.on_paint = [](ui::Widget const& self, ui::DrawList& out) {
                out.rectangle(self.bounds, editor_theme.chrome, editor_theme.control_radius, editor_theme.warning);
            };
            add_label(error, "launcher.error-message", {12.F, 9.F, width - 24.F, error_height - 18.F}, error_,
                      style_->role(ui::TextRole::Control), editor_theme.warning, ui::TextOverflow::Wrap);
            root.add(std::move(error));
        }
        if (!recent_.empty()) {
            float const forget_w = btn_w(L"Remove from list", 116.F);
            float const open_w = btn_w(L"Open project", 108.F);
            add_button(root, "launcher.forget", {margin, footer, forget_w, button_h}, L"Remove from list", Command::Forget,
                       {.quiet = true});
            add_button(root, "launcher.open", {size.width - margin - open_w, footer, open_w, button_h}, L"Open project", Command::Open,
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
            host_.invalidate();
        }
        return handled;
    }

    ui::TypographyProfile              profile_ = load_launcher_profile();
    std::shared_ptr<ui::UiStyle const> style_ = ui::make_shared_ui_style(editor_theme, profile_);
    std::vector<editor::RecentProject> recent_;
    std::size_t                        selection_ = 0;
    float                              scroll_ = 0.F;
    bool                               reveal_selection_ = false;
    bool                               focus_selection_ = false;
    std::wstring                       error_;
    SelectedProject                    project_;
    Command                            pending_ = Command::None;
    ui::Tree                           tree_;
    ui::CollectionView                 collection_;
    ui::Controls   controls_{tree_, style_, [this](bool layout) { tree_.invalidate(layout ? ui::Dirty::Layout : ui::Dirty::Paint); }};
    SoftwareWindow host_{L"TajsEngine Projects", {.cx = 728, .cy = 476 + static_cast<LONG>(window_caption_height)}};
};
} // namespace

SelectedProject select_project() { return Launcher().run(); }

namespace {
class StartupProgress {
public:
    explicit StartupProgress(std::wstring name) : name_(std::move(name)) {
        arrange();
        host_.bind(tree_, [this] { arrange(); }, [](ui::InputEvent const&) { return false; });
        host_.window.show();
        host_.repaint();
    }

    void run(std::atomic<int> const& progress) {
        while (host_.window.poll()) {
            auto const stage = progress.load();
            if (stage == static_cast<int>(editor::StartupStage::Ready)) {
                return;
            }
            host_.check_paint();
            if (stage_ != stage) {
                stage_ = stage;
                tree_.invalidate(ui::Dirty::Layout);
                host_.repaint();
            }
            platform::Window::wait_for_events(16);
        }
    }

private:
    void arrange() {
        if (!ui::has(tree_.dirty(), ui::Dirty::Layout)) {
            return;
        }
        constexpr std::array stages{L"Initializing graphics device…", L"Preparing editor graphics…", L"Opening project…"};
        auto const           active = stage_;
        auto const           size = host_.client().dips();
        float const          caption_h = style_->caption_height(window_caption_height);
        auto                 root = ui::control_widget("startup", ui::Role::Window, {}, L"Starting TajsEngine");
        root.style = style_;
        editor::add_window_caption(root, host_.window, size.width, L"Starting TajsEngine", *style_);
        root.on_paint = [active, caption_h](ui::Widget const& self, ui::DrawList& out) {
            auto const     bounds = self.bounds;
            ui::Rect const icon{margin, caption_h + margin, 46.F, 46.F};
            out.rectangle(icon, editor_theme.panel, editor_theme.panel_radius, editor_theme.border);
            out.symbol(icon, folder_icon, 20.F, editor_theme.accent);
            constexpr float gap = 5.F;
            auto const      width = (bounds.width - 2.F * (margin + gap)) / 3.F;
            for (int step = 0; step < 3; ++step) {
                auto const color = step == active ? editor_theme.accent : step < active ? editor_theme.selection : editor_theme.border;
                out.rectangle({margin + static_cast<float>(step) * (width + gap), bounds.height - margin - 5.F, width, 5.F}, color, 2.5F);
            }
        };
        constexpr float text_x = margin + 62.F;
        auto const      text_width = size.width - text_x - margin;
        auto const      project_style = style_->override_role(ui::TextRole::Title, {.em_dip = 22.F});
        float const     project_h = std::max(29.F, std::ceil(ui::role_line_height(project_style)) + 2.F);
        add_label(root, "startup.project", {text_x, caption_h + margin - 2.F, text_width, project_h}, name_, project_style,
                  editor_theme.text);
        auto const  status = active >= 0 ? stages[static_cast<std::size_t>(active)] : L"Starting editor…";
        float const status_h = std::max(22.F, std::ceil(style_->line_height(ui::TextRole::Body)) + 2.F);
        add_label(root, "startup.stage", {text_x, caption_h + margin + project_h, text_width, status_h}, status,
                  style_->role(ui::TextRole::Body), editor_theme.muted);
        tree_.replace(std::move(root));
        tree_.arrange({0.F, 0.F, size.width, size.height});
    }

    std::shared_ptr<ui::UiStyle const> style_ = ui::make_shared_ui_style(editor_theme, load_launcher_profile());
    std::wstring                       name_;
    int                                stage_ = -1;
    ui::Tree                           tree_;
    SoftwareWindow host_{L"Starting TajsEngine", {.cx = 460, .cy = 118 + static_cast<LONG>(window_caption_height)}, false};
};
} // namespace

struct EditorStartupWindow::View {
    // Keep HWND, software graphics and UI Automation on one pumping thread.
    // Only the latest stage crosses threads, including on exceptional teardown.
    std::atomic<int>       stage{-1};
    platform::WindowWorker worker{"Editor startup progress"};

    explicit View(std::wstring name) {
        worker.submit([&progress = stage, name = std::move(name)]() mutable {
            try {
                StartupProgress(std::move(name)).run(progress);
            } catch (std::exception const& error) {
                core::log_format(core::LogLevel::Warning, "launcher", "Could not show editor startup progress: {}", error.what());
            }
        });
    }

    ~View() { stage.store(static_cast<int>(editor::StartupStage::Ready)); }
};

EditorStartupWindow::EditorStartupWindow(std::wstring name) {
    try {
        view_ = std::make_unique<View>(std::move(name));
    } catch (std::exception const& error) {
        core::log_format(core::LogLevel::Warning, "launcher", "Could not show editor startup progress: {}", error.what());
    }
}

EditorStartupWindow::~EditorStartupWindow() = default;

void EditorStartupWindow::update(editor::StartupStage stage) {
    if (stage == editor::StartupStage::Ready) {
        view_.reset();
    } else if (view_) {
        view_->stage.store(static_cast<int>(stage));
    }
}
} // namespace tajs::application
