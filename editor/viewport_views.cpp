#include "editor/viewport_views.h"

#include "editor/editor_theme.h"
#include "engine/platform/window_appearance.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <stdexcept>
#include <string>
#include <utility>

namespace tajs::editor {
namespace {
using renderer::Output;
using Group = ViewGroup;

constexpr std::array views{
    ViewInfo{Output::Lighting, Group::Scene, L"Composited scene lighting.",
             L"Composited scene lighting, materials and shadows.", L"lit final beauty raster"},
    ViewInfo{Output::PathReference, Group::Scene, L"Progressive reference lighting.",
             L"Progressive reference lighting. Samples accumulate while the camera is still.", L"path tracing pathtraced pt ground truth"},
    ViewInfo{Output::ShadowMap, Group::Lighting, L"Light depth. Near is dark.",
             L"Directional light depth. Dark is nearer to the light.", L"shadow depth sun"},
    ViewInfo{Output::Visibility, Group::Lighting, L"White lit, black occluded.",
             L"Direct-light visibility. White is lit, black is occluded.", L"visibility mask shadow direct"},
    ViewInfo{Output::Occlusion, Group::Lighting, L"White exposed, black occluded.",
             L"Ambient visibility. White is exposed, black is occluded.", L"ao ssao gtao rtao ambient occlusion"},
    ViewInfo{Output::Reflections, Group::Lighting, L"Reflections weighted by hit confidence.",
             L"Reflected light weighted by hit confidence.", L"ssr screen hybrid specular reflections"},
    ViewInfo{Output::ProbeDiffuse, Group::Lighting, L"Diffuse from world-space probes.",
             L"Diffuse lighting reconstructed from the world-space probe cache.", L"gi indirect diffuse probes irradiance"},
    ViewInfo{Output::Depth, Group::Geometry, L"Near bright, far dark (log depth).",
             L"Logarithmic camera depth. Near is bright, far is dark.", L"depth z buffer distance near far"},
    ViewInfo{Output::Normals, Group::Geometry, L"RGB encodes world normals.",
             L"World-space normal XYZ is encoded in red, green and blue.", L"normal xyz gbuffer surface"},
    ViewInfo{Output::MotionVectors, Group::Geometry, L"RG: motion. Black: no history.",
             L"Red/green show X/Y motion. Neutral gray is still, black has no history.", L"motion vectors velocity reprojection temporal"},
    ViewInfo{Output::SurfaceId, Group::Geometry, L"Color from ID. Black: background.",
             L"Colors are hashed from entity IDs. Black is background.", L"object id entity id surface mesh segmentation"},
    ViewInfo{Output::BaseColor, Group::Materials, L"Base color without lighting.",
             L"Material base color shown without lighting.", L"albedo diffuse color basecolor unlit"},
    ViewInfo{Output::Roughness, Group::Materials, L"Black smooth, white rough.",
             L"Black is smooth, white is rough.", L"roughness gloss material"},
    ViewInfo{Output::Metallic, Group::Materials, L"Black dielectric, white metallic.",
             L"Black is dielectric, white is metallic.", L"metal metallic metalness dielectric material"},
    ViewInfo{Output::Emission, Group::Materials, L"Emitted light with exposure.",
             L"Light emitted by surfaces, shown with display exposure.", L"emissive emission self illumination material"}
};

static_assert([] {
    std::array<bool, renderer::outputs.size()> found{};
    for (const auto &view : views) {
        const auto index = static_cast<unsigned>(view.output);
        if (index >= found.size() || found[index]) {
            return false;
        }
        found[index] = true;
    }
    return std::ranges::all_of(found, [](bool covered) { return covered; });
}(), "Every renderer output must have one viewport entry.");

constexpr std::array groups{L"Scene", L"Lighting", L"Geometry", L"Materials"};
constexpr wchar_t window_class[] = L"TajsEngineViewportViews";
constexpr int search_id = 1, list_id = 2;
constexpr int row_height = 25;

std::wstring lowercase(std::wstring_view value) {
    std::wstring result(value);
    std::ranges::transform(result, result.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return result;
}

bool matches(std::wstring_view text, std::wstring_view query) {
    constexpr std::wstring_view space = L" \t\r\n";
    for (auto start = query.find_first_not_of(space); start != std::wstring_view::npos;
         start = query.find_first_not_of(space)) {
        query.remove_prefix(start);
        const auto end = query.find_first_of(space);
        if (!text.contains(query.substr(0, end))) {
            return false;
        }
        if (end == std::wstring_view::npos) {
            break;
        }
        query.remove_prefix(end);
    }
    return true;
}

const wchar_t *name(Output output) {
    return renderer::outputs[static_cast<unsigned>(output)].name;
}
} // namespace

const ViewInfo &view_info(Output output) {
    const auto found = std::ranges::find(views, output, &ViewInfo::output);
    return found == views.end() ? views.front() : *found;
}

int view_shortcut(Output output) {
    const auto found = std::ranges::find(renderer::viewport_outputs, output);
    const int key = static_cast<int>(found - renderer::viewport_outputs.begin()) + 1;
    return key <= 9 ? key : 0;
}

ViewPicker::~ViewPicker() { close(); }

void ViewPicker::show(HWND owner, HWND anchor, HFONT body, HFONT heading, Output output,
                      std::function<void(Output)> choose_callback, std::function<void()> escape_callback) {
    if (window_) {
        return;
    }
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW registered{};
    if (!GetClassInfoW(instance, window_class, &registered)) {
        const WNDCLASSW descriptor{.lpfnWndProc = procedure, .hInstance = instance,
                                   .hCursor = LoadCursorW(nullptr, IDC_ARROW), .lpszClassName = window_class};
        if (!RegisterClassW(&descriptor)) {
            throw std::runtime_error("Could not register the view picker.");
        }
    }
    body_ = body;
    heading_ = heading;
    active_ = output;
    choose_ = std::move(choose_callback);
    escape_ = std::move(escape_callback);
    RECT origin{};
    GetWindowRect(anchor, &origin);
    MONITORINFO monitor{.cbSize = sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromRect(&origin, MONITOR_DEFAULTTONEAREST), &monitor)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &monitor.rcWork, 0);
    }
    const auto &work = monitor.rcWork;
    const int width = std::max(1L, std::min(370L, work.right - work.left));
    const int height = std::max(1L, std::min(605L, work.bottom - work.top));
    const int x = std::clamp(static_cast<int>(origin.left), static_cast<int>(work.left), static_cast<int>(work.right) - width);
    const int y = std::clamp(static_cast<int>(origin.bottom) + 4, static_cast<int>(work.top),
                             static_cast<int>(work.bottom) - height);
    if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, window_class, L"Viewport views", WS_POPUP | WS_CLIPCHILDREN,
                         x, y, width, height, owner, nullptr, instance, this)) {
        throw std::runtime_error("Could not open the view picker.");
    }

    RECT area{};
    GetClientRect(window_, &area);
    const auto control = [&](const wchar_t *type, int id, DWORD style, int left, int top, int w, int h) {
        const auto child = CreateWindowExW(0, type, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                                           left, top, w, h, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                           instance, nullptr);
        if (child) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(body_), FALSE);
            SetWindowSubclass(child, input, 1, reinterpret_cast<DWORD_PTR>(this));
        }
        return child;
    };
    search_ = control(L"EDIT", search_id, ES_AUTOHSCROLL, 10, 34, area.right - 20, 26);
    list_ = control(L"LISTBOX", list_id, LBS_HASSTRINGS | LBS_OWNERDRAWFIXED | LBS_NOTIFY |
                    LBS_NOINTEGRALHEIGHT | WS_VSCROLL, 5, 66, area.right - 10, std::max(25L, area.bottom - 126));
    if (!search_ || !list_) {
        close();
        throw std::runtime_error("Could not create the view picker controls.");
    }
    theme::style_scrollbars(list_);
    SendMessageW(search_, EM_SETLIMITTEXT, 128, 0);
    SendMessageW(search_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, row_height);
    description_ = {12, area.bottom - 52, area.right - 12, area.bottom - 10};
    filter();
    ShowWindow(window_, SW_SHOW);
    SetFocus(search_);
}

void ViewPicker::close() {
    if (const auto window = std::exchange(window_, nullptr)) {
        DestroyWindow(window);
    }
}

void ViewPicker::filter() {
    wchar_t buffer[129]{};
    GetWindowTextW(search_, buffer, static_cast<int>(std::size(buffer)));
    const auto query = lowercase(buffer);
    const bool visible = IsWindowVisible(list_) != FALSE;
    if (visible) {
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
    }
    SendMessageW(list_, LB_RESETCONTENT, 0, 0);
    rows_.clear();

    auto last_group = -1;
    int candidate = -1;
    int best = -1;
    const auto add = [&](Row row) {
        const auto result = SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.name.data()));
        if (result >= 0) {
            rows_.push_back(row);
        }
        return static_cast<int>(result);
    };
    for (const auto &view : views) {
        const auto group = static_cast<int>(view.group);
        const auto title = lowercase(name(view.output));
        const auto terms = title + L" " + lowercase(groups[group]) + L" " + std::wstring(view.keywords) + L" " + lowercase(view.legend);
        if (!matches(terms, query)) {
            continue;
        }
        if (group != last_group) {
            add({groups[group]});
            last_group = group;
        }
        const int row = add({name(view.output), &view});
        const int weight = query.empty() ? (view.output == active_ ? 3 : 0) :
                           title == query ? 3 : title.starts_with(query) ? 2 : title.contains(query) ? 1 : 0;
        if (row >= 0 && weight > best) {
            candidate = row;
            best = weight;
        }
    }
    SendMessageW(list_, LB_SETCURSEL, candidate, 0);
    if (visible) {
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list_, nullptr, FALSE);
    }
    InvalidateRect(window_, &description_, FALSE);
}

int ViewPicker::selected() const {
    return static_cast<int>(SendMessageW(list_, LB_GETCURSEL, 0, 0));
}

void ViewPicker::move(int direction) {
    int row = selected();
    if (row < 0 && direction < 0) {
        row = static_cast<int>(rows_.size());
    }
    for (row += direction; row >= 0 && static_cast<std::size_t>(row) < rows_.size(); row += direction) {
        if (rows_[row].view) {
            SendMessageW(list_, LB_SETCURSEL, row, 0);
            InvalidateRect(window_, &description_, FALSE);
            break;
        }
    }
}

void ViewPicker::choose(int row) {
    if (row >= 0 && static_cast<std::size_t>(row) < rows_.size() && rows_[row].view) {
        const auto output = rows_[row].view->output;
        close();
        choose_(output);
    }
}

void ViewPicker::handle_escape() {
    close();
    escape_();
}

int ViewPicker::row_at(LPARAM position) const {
    const auto item = SendMessageW(list_, LB_ITEMFROMPOINT, 0, position);
    const int row = LOWORD(item);
    const POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    RECT area{};
    if (HIWORD(item) || static_cast<std::size_t>(row) >= rows_.size() || !rows_[row].view ||
        SendMessageW(list_, LB_GETITEMRECT, row, reinterpret_cast<LPARAM>(&area)) == LB_ERR || !PtInRect(&area, point)) {
        return -1;
    }
    return row;
}

void ViewPicker::draw_row(const DRAWITEMSTRUCT &item) const {
    const auto &area = item.rcItem;
    const auto dc = item.hDC;
    theme::fill(dc, area, theme::panel);
    if (item.itemID >= rows_.size()) {
        return;
    }
    const auto &row = rows_[item.itemID];
    if (!row.view) {
        theme::label(dc, heading_, {area.left + 10, area.top, area.right - 8, area.bottom}, row.name, theme::muted);
        return;
    }
    if (item.itemState & ODS_SELECTED) {
        theme::rounded(dc, {area.left + 2, area.top + 1, area.right - 2, area.bottom - 1}, theme::field, 8);
    }
    if (row.view->output == active_) {
        theme::label(dc, heading_, {area.left + 7, area.top, area.left + 25, area.bottom}, L"\u2713", theme::accent, DT_CENTER);
    }
    theme::label(dc, body_, {area.left + 28, area.top, area.right - 30, area.bottom}, row.name, theme::text);
    if (const int key = view_shortcut(row.view->output)) {
        const wchar_t digit = static_cast<wchar_t>(L'0' + key);
        theme::label(dc, body_, {area.right - 26, area.top, area.right - 9, area.bottom}, {&digit, 1}, theme::muted, DT_RIGHT);
    }
}

LRESULT ViewPicker::message(HWND window, UINT type, WPARAM wparam, LPARAM lparam) {
    switch (type) {
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                close();
                return 0;
            }
            break;
        case WM_CLOSE: handle_escape(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: {
            const auto dc = reinterpret_cast<HDC>(wparam);
            const auto color = type == WM_CTLCOLORLISTBOX ? theme::panel : theme::field;
            SetTextColor(dc, theme::text);
            SetBkColor(dc, color);
            SetDCBrushColor(dc, color);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        case WM_DRAWITEM:
            draw_row(*reinterpret_cast<const DRAWITEMSTRUCT *>(lparam));
            return TRUE;
        case WM_COMMAND:
            if (LOWORD(wparam) == search_id && HIWORD(wparam) == EN_CHANGE && list_) {
                filter();
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            RECT area{};
            GetClientRect(window, &area);
            theme::fill(dc, area, theme::panel);
            SetDCBrushColor(dc, theme::border);
            FrameRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            theme::label(dc, heading_, {12, 1, area.right - 12, 32}, L"Find a viewport view", theme::text);
            theme::label(dc, body_, {12, 1, area.right - 12, 32}, L"Esc to close", theme::muted, DT_RIGHT);
            theme::fill(dc, {12, description_.top - 7, area.right - 12, description_.top - 6}, theme::border);
            const auto row = selected();
            const auto instruction = row >= 0 && static_cast<std::size_t>(row) < rows_.size() && rows_[row].view
                                     ? rows_[row].view->legend : L"No matching views. Try a name or a shortcut term such as AO.";
            auto description = description_;
            SelectObject(dc, body_);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, theme::muted);
            DrawTextW(dc, instruction.data(), static_cast<int>(instruction.size()), &description, DT_WORDBREAK | DT_NOPREFIX);
            EndPaint(window, &paint);
            return 0;
        }
    }
    return DefWindowProcW(window, type, wparam, lparam);
}

LRESULT CALLBACK ViewPicker::procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam) {
    if (type == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        auto *self = static_cast<ViewPicker *>(create->lpCreateParams);
        self->window_ = window;
        SetPropW(window, platform::native_appearance_property, reinterpret_cast<HANDLE>(1));
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto *self = reinterpret_cast<ViewPicker *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (type == WM_NCDESTROY && self) {
        self->window_ = nullptr;
        self->search_ = nullptr;
        self->list_ = nullptr;
        RemovePropW(window, platform::native_appearance_property);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return self && self->window_ == window ? self->message(window, type, wparam, lparam) :
                                             DefWindowProcW(window, type, wparam, lparam);
}

LRESULT CALLBACK ViewPicker::input(HWND window, UINT type, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context) {
    auto &self = *reinterpret_cast<ViewPicker *>(context);
    const bool nav = wparam == VK_UP || wparam == VK_DOWN || wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_F7;
    if (type == WM_GETDLGCODE && lparam && nav) {
        return DLGC_WANTMESSAGE;
    }
    if (type == WM_KEYDOWN && nav) {
        if (wparam == VK_RETURN) {
            self.choose(self.selected());
        } else if (wparam == VK_ESCAPE || wparam == VK_F7) {
            self.handle_escape();
        } else {
            self.move(wparam == VK_UP ? -1 : 1);
        }
        return 0;
    }
    if (type == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
        return 0;
    }
    if (window == self.list_ && type == WM_LBUTTONUP) {
        const int row = self.row_at(lparam);
        const auto result = DefSubclassProc(window, type, wparam, lparam);
        self.choose(row);
        return result;
    }
    if (window == self.list_ && (type == WM_MOUSEMOVE || type == WM_LBUTTONDOWN)) {
        const int row = self.row_at(lparam);
        if (type == WM_LBUTTONDOWN && row < 0) {
            return 0;
        }
        if (row >= 0 && self.selected() != row) {
            SendMessageW(self.list_, LB_SETCURSEL, row, 0);
            InvalidateRect(self.window_, &self.description_, FALSE);
        }
    }
    return DefSubclassProc(window, type, wparam, lparam);
}

} // namespace tajs::editor
