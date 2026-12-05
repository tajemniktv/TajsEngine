#include "editor/project_scene_tabs.h"

#include "editor/editor_theme.h"

#include <algorithm>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace tajs::editor {
namespace {

constexpr wchar_t class_name[] = L"TajsEngineProjectSceneTabs";
constexpr int overflow_id = 1;
constexpr int add_id = 2;
constexpr int add_width = 31;
constexpr int first_tab_id = 10;
constexpr int overflow_width = 94;
constexpr int horizontal_padding = 12;
constexpr int gap = 4;

HWND make_button(HWND parent, int id, const wchar_t *label) {
    return CreateWindowExW(0, L"BUTTON", label, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

void position_button(HWND button, int x, int width, int height) {
    SetWindowPos(button, nullptr, x, 2, width, height, SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS);
}

} // namespace

ProjectSceneTabs::~ProjectSceneTabs() { close(); }

void ProjectSceneTabs::create(HWND parent, HFONT font, std::function<void(int)> open_scene,
                              std::function<void()> show_more, std::function<void()> new_scene) {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW registered{};
    if (!GetClassInfoW(instance, class_name, &registered)) {
        const WNDCLASSW descriptor{.lpfnWndProc = procedure, .hInstance = instance,
                                   .hCursor = LoadCursorW(nullptr, IDC_ARROW), .lpszClassName = class_name};
        if (!RegisterClassW(&descriptor)) {
            throw std::runtime_error("Could not register the project scene tabs.");
        }
    }
    font_ = font;
    open_scene_ = std::move(open_scene);
    show_more_ = std::move(show_more);
    new_scene_ = std::move(new_scene);
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, class_name, L"Project scenes", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                         0, 0, 0, 0, parent, nullptr, instance, this)) {
        throw std::runtime_error("Could not create the project scene tabs.");
    }
    overflow_ = make_button(window_, overflow_id, L"More scenes");
    add_ = make_button(window_, add_id, L"New scene");
    if (!overflow_ || !add_) {
        close();
        throw std::runtime_error("Could not create the scene tabs overflow button.");
    }
}

void ProjectSceneTabs::close() {
    if (window_) {
        DestroyWindow(window_);
    }
}

void ProjectSceneTabs::update(std::span<const std::filesystem::path> scenes, const std::filesystem::path &active,
                              std::wstring_view scene_name, bool dirty) {
    if (active_ == active && scene_name_ == scene_name && std::ranges::equal(scenes_, scenes)) {
        set_dirty(dirty);
        return;
    }
    scenes_.assign(scenes.begin(), scenes.end());
    active_ = active;
    scene_name_ = scene_name;
    dirty_ = dirty;

    tabs_.clear();
    std::unordered_map<std::wstring, std::size_t> name_counts;
    std::unordered_map<std::wstring, std::size_t> filename_counts;
    for (const auto &path : scenes_) {
        ++name_counts[path.stem().wstring()];
        ++filename_counts[path.filename().wstring()];
    }
    bool has_current = false;
    for (std::size_t index = 0; index < scenes_.size(); ++index) {
        const auto &path = scenes_[index];
        const bool current = !has_current && !active_.empty() && path == active_;
        auto label = path.stem().wstring();
        if (name_counts[label] > 1) {
            auto filename = path.filename().wstring();
            if (filename_counts[filename] == 1) {
                label = std::move(filename);
            } else {
                label += L" / " + path.parent_path().filename().wstring();
            }
        }
        tabs_.push_back({std::move(label), static_cast<int>(index), current});
        has_current |= current;
    }
    if (!has_current && !scene_name_.empty()) {
        tabs_.push_back({scene_name_, -1, true});
    }
    layout();
}

void ProjectSceneTabs::set_dirty(bool dirty) {
    if (dirty_ == dirty) {
        return;
    }
    dirty_ = dirty;
    const auto current = std::ranges::find_if(visible_, [&](std::size_t index) { return tabs_[index].current; });
    if (current != visible_.end()) {
        update_button(buttons_[current - visible_.begin()], tabs_[*current]);
    }
}

void ProjectSceneTabs::update_button(HWND button, const Tab &tab) const {
    auto name = tab.label;
    if (tab.current) {
        name += dirty_ ? L" (current scene, unsaved changes)" : L" (current scene)";
    }
    SetWindowTextW(button, name.c_str());
    InvalidateRect(button, nullptr, FALSE);
}

void ProjectSceneTabs::layout() {
    if (!window_ || !overflow_) {
        return;
    }
    RECT area{};
    GetClientRect(window_, &area);
    const int width = static_cast<int>(area.right) - 2 * horizontal_padding - add_width - gap;
    const int height = static_cast<int>(area.bottom) - 4;
    if (width <= 0 || height <= 0) {
        return;
    }

    std::vector<int> widths;
    widths.reserve(tabs_.size());
    std::optional<std::size_t> current;
    const auto dc = GetDC(window_);
    const auto old_font = dc ? SelectObject(dc, font_) : nullptr;
    for (std::size_t index = 0; index < tabs_.size(); ++index) {
        const auto &tab = tabs_[index];
        SIZE extent{80, 0};
        if (dc) {
            GetTextExtentPoint32W(dc, tab.label.data(), static_cast<int>(tab.label.size()), &extent);
        }
        widths.push_back(std::clamp(static_cast<int>(extent.cx) + 28, 79, 185));
        if (tab.current) {
            current = index;
        }
    }
    if (dc) {
        if (old_font) {
            SelectObject(dc, old_font);
        }
        ReleaseDC(window_, dc);
    }

    const auto total = std::accumulate(widths.begin(), widths.end(), std::size_t{0}) +
                       (widths.empty() ? 0 : (widths.size() - 1) * gap);
    const bool overflow = total > static_cast<std::size_t>(width);
    const int available = std::max(0, width - (overflow ? overflow_width + gap : 0));
    int remaining = available + gap;
    if (current) {
        widths[*current] = std::min(widths[*current], available);
        remaining -= widths[*current] + gap;
    }
    visible_.clear();
    for (std::size_t index = 0; index < tabs_.size(); ++index) {
        if (index == current) {
            if (widths[index] > 0) {
                visible_.push_back(index);
            }
            continue;
        }
        if (widths[index] + gap <= remaining) {
            remaining -= widths[index] + gap;
            visible_.push_back(index);
        }
    }

    int x = horizontal_padding;
    std::size_t slot = 0;
    for (const auto index : visible_) {
        if (slot == buttons_.size()) {
            const auto button = make_button(window_, first_tab_id + static_cast<int>(slot), L"");
            if (!button) {
                break;
            }
            buttons_.push_back(button);
        }
        const auto button = buttons_[slot++];
        update_button(button, tabs_[index]);
        position_button(button, x, widths[index], height);
        x += widths[index] + gap;
    }
    for (; slot < buttons_.size(); ++slot) {
        ShowWindow(buttons_[slot], SW_HIDE);
    }
    if (overflow || visible_.size() > buttons_.size()) {
        position_button(overflow_, x, std::min(overflow_width, static_cast<int>(area.right) - x), height);
        x += overflow_width + gap;
    } else {
        ShowWindow(overflow_, SW_HIDE);
    }
    position_button(add_, x, add_width, height);
    InvalidateRect(window_, nullptr, FALSE);
}

bool ProjectSceneTabs::draw(const DRAWITEMSTRUCT &item) const {
    if (item.CtlID == add_id) {
        const auto area = item.rcItem;
        theme::fill(item.hDC, area, theme::chrome);
        const auto style = theme::button_style(item, theme::chrome);
        if (style.pressed || style.focused) {
            theme::paint_button(item.hDC, font_, area, L"+", style);
        } else {
            theme::label(item.hDC, font_, area, L"+", theme::muted, DT_CENTER);
        }
        return true;
    }
    const auto slot = static_cast<std::size_t>(item.CtlID - first_tab_id);
    const bool overflow = item.CtlID == overflow_id;
    if (!overflow && slot >= visible_.size()) {
        return false;
    }
    const auto &area = item.rcItem;
    const auto dc = item.hDC;
    const bool current = !overflow && tabs_[visible_[slot]].current;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    theme::fill(dc, area, theme::chrome);
    if (pressed || current || overflow) {
        theme::rounded(dc, area, pressed ? theme::selected : current ? theme::accent : theme::panel, 8);
    }

    const bool unsaved = current && dirty_;
    const auto caption = overflow ? std::wstring_view(L"More scenes") : std::wstring_view(tabs_[visible_[slot]].label);
    theme::label(dc, font_, {area.left + 9, area.top, area.right - (unsaved ? 19 : 9), area.bottom},
                 caption, current && !pressed ? theme::canvas : current ? theme::text : theme::muted);
    if (unsaved) {
        const int y = (area.top + area.bottom) / 2;
        theme::rounded(dc, {area.right - 12, y - 3, area.right - 6, y + 3}, pressed ? theme::warning : theme::canvas, 6);
    }
    if (item.itemState & ODS_FOCUS) {
        RECT focus = area;
        InflateRect(&focus, -2, -2);
        SetDCBrushColor(dc, current && !pressed ? theme::canvas : theme::accent);
        FrameRect(dc, &focus, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    return true;
}

LRESULT CALLBACK ProjectSceneTabs::procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam) {
    if (type == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        auto *self = static_cast<ProjectSceneTabs *>(create->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto *self = reinterpret_cast<ProjectSceneTabs *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self) {
        switch (type) {
            case WM_NCDESTROY:
                self->window_ = nullptr;
                self->overflow_ = nullptr;
                self->buttons_.clear();
                self->visible_.clear();
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                break;
            case WM_ERASEBKGND:
                return 1;
            case WM_SIZE:
                self->layout();
                return 0;
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                const auto dc = BeginPaint(window, &paint);
                theme::fill(dc, paint.rcPaint, theme::chrome);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_DRAWITEM:
                return self->draw(*reinterpret_cast<const DRAWITEMSTRUCT *>(lparam));
            case WM_COMMAND: {
                if (HIWORD(wparam) != BN_CLICKED || !lparam) {
                    break;
                }
                const unsigned id = LOWORD(wparam);
                if (id == add_id && self->new_scene_) {
                    self->new_scene_();
                } else if (id == overflow_id && self->show_more_) {
                    self->show_more_();
                } else if (id >= first_tab_id && id - first_tab_id < self->visible_.size() && self->open_scene_) {
                    const auto &tab = self->tabs_[self->visible_[id - first_tab_id]];
                    if (!tab.current && tab.catalog_index >= 0) {
                        self->open_scene_(tab.catalog_index);
                    }
                }
                return 0;
            }
        }
    }
    return DefWindowProcW(window, type, wparam, lparam);
}

} // namespace tajs::editor
