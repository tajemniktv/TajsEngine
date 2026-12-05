#include "editor/outliner.h"

#include "editor/editor_controls.h"
#include "editor/scene_tools.h"

#include <windowsx.h>

#include <algorithm>
#include <array>
#include <utility>

namespace tajs::editor {
namespace {

constexpr unsigned list_id = 450;
constexpr unsigned search_id = 460;
constexpr int visibility_width = 34;
constexpr std::array names{L"Box", L"Column", L"Mesh", L"Point light", L"Spotlight", L"Group"};
constexpr std::array glyphs{L"\u25A1", L"\u25CB", L"\u25C7", L"\u2609", L"\u25B3", L"\u229E"};

void visibility_icon(HDC dc, RECT row, bool hidden) {
    const int x = row.right - visibility_width / 2;
    const int y = (row.top + row.bottom) / 2;
    const auto old_pen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    SetDCPenColor(dc, hidden ? theme::muted : theme::live);
    const POINT upper[]{{x - 8, y}, {x - 4, y - 6}, {x + 4, y - 6}, {x + 8, y}};
    const POINT lower[]{{x + 8, y}, {x + 4, y + 6}, {x - 4, y + 6}, {x - 8, y}};
    PolyBezier(dc, upper, 4);
    PolyBezier(dc, lower, 4);
    if (hidden) {
        const POINT slash[]{{x - 6, y + 6}, {x + 7, y - 6}};
        Polyline(dc, slash, 2);
    } else {
        Ellipse(dc, x - 2, y - 2, x + 3, y + 3);
    }
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
}

} // namespace

Outliner::~Outliner() {
    close();
}

void Outliner::open(HWND parent, HFONT body, HFONT heading, Perform perform) {
    parent_ = parent;
    body_ = body;
    heading_ = heading;
    perform_ = std::move(perform);
    list_ = controls::create(parent, body, L"LISTBOX", L"", list_id, LBS_NOTIFY | LBS_OWNERDRAWFIXED |
                             LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
    search_ = controls::search_field(parent, body, search_id, L"Find objects");
    theme::style_scrollbars(list_);
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, theme::control_height);
    if (!SetWindowSubclass(list_, list_message, 1, reinterpret_cast<DWORD_PTR>(this))) {
        throw std::runtime_error("Could not initialize the Outliner.");
    }
}

void Outliner::close() {
    if (const auto list = std::exchange(list_, nullptr)) {
        RemoveWindowSubclass(list, list_message, 1);
        DestroyWindow(list);
    }
    if (const auto search = std::exchange(search_, nullptr)) {
        DestroyWindow(search);
    }
}

void Outliner::layout(RECT bounds) {
    bounds_ = bounds;
    const bool visible = !IsRectEmpty(&bounds);
    if (visible) {
        const int width = bounds.right - bounds.left;
        constexpr UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS;
        SetWindowPos(search_, nullptr, bounds.left + 10, bounds.top + 39, width - 20, 26, flags);
        SetWindowPos(list_, nullptr, bounds.left + 4, bounds.top + 72, width - 8,
                     std::max(0L, bounds.bottom - bounds.top - 118), flags);
    }
    ShowWindow(search_, visible ? SW_SHOWNA : SW_HIDE);
    ShowWindow(list_, visible && !visible_rows_.empty() ? SW_SHOWNA : SW_HIDE);
}

void Outliner::set_scene(const scene::SceneDocument &document, std::span<const std::uint8_t> hidden, bool sun_hidden) {
    rows_.clear();
    rows_.reserve(document.objects.size() + 1);
    rows_.push_back({directional_light, 0, 0, L"Directional light", L"\u2600", sun_hidden});
    for (const auto &entry : scene_outliner(document)) {
        const auto &object = document.objects[entry.object];
        const auto shape = static_cast<unsigned>(object.shape);
        auto caption = object.name.empty() ? std::wstring(names[shape]) + L" " + std::to_wstring(entry.object + 1)
                                          : wide(object.name);
        rows_.push_back({static_cast<int>(entry.object), object.id, entry.depth, std::move(caption), glyphs[shape],
                         !hidden.empty() && hidden[entry.object] != 0});
    }
    refresh(true);
}

void Outliner::set_selection(scene::EntityId entity, bool sun) {
    selected_entity_ = entity;
    selected_sun_ = sun;
    sync_selection();
}

void Outliner::focus_search() const {
    SetFocus(search_);
    SendMessageW(search_, EM_SETSEL, 0, -1);
}

const Outliner::Row *Outliner::row_at(int index) const {
    return index >= 0 && static_cast<std::size_t>(index) < visible_rows_.size()
        ? &rows_[visible_rows_[index]] : nullptr;
}

void Outliner::sync_selection() const {
    const auto found = std::ranges::find_if(visible_rows_, [&](std::size_t index) {
        const auto &row = rows_[index];
        return row.entity == selected_entity_ && (selected_entity_ != 0 || selected_sun_);
    });
    SendMessageW(list_, LB_SETCURSEL, found == visible_rows_.end() ? -1 : found - visible_rows_.begin(), 0);
}

void Outliner::refresh(bool preserve_scroll) {
    const auto query = controls::control_text(search_);
    const auto scroll = preserve_scroll ? SendMessageW(list_, LB_GETTOPINDEX, 0, 0) : 0;
    const bool visible = IsWindowVisible(list_);
    if (visible) {
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
    }
    SendMessageW(list_, LB_RESETCONTENT, 0, 0);
    visible_rows_.clear();
    for (std::size_t index = 0; index < rows_.size(); ++index) {
        const auto &row = rows_[index];
        if (controls::contains(row.name, query)) {
            if (SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.name.c_str())) < 0) {
                break;
            }
            visible_rows_.push_back(index);
        }
    }
    sync_selection();
    SendMessageW(list_, LB_SETTOPINDEX, scroll, 0);
    if (visible) {
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list_, nullptr, FALSE);
    }
    ShowWindow(list_, !visible_rows_.empty() && !IsRectEmpty(&bounds_) ? SW_SHOWNA : SW_HIDE);
    if (!IsRectEmpty(&bounds_)) {
        InvalidateRect(parent_, &bounds_, FALSE);
    }
}

bool Outliner::command(unsigned id, unsigned notice) {
    if (id == search_id) {
        if (notice == EN_CHANGE && search_) {
            refresh(false);
        }
        return true;
    }
    if (id != list_id) {
        return false;
    }
    if (const auto row = row_at(static_cast<int>(SendMessageW(list_, LB_GETCURSEL, 0, 0)))) {
        if (notice == LBN_SELCHANGE) {
            perform_(Action::SelectObject, row->object, row->entity);
        } else if (notice == LBN_DBLCLK) {
            perform_(Action::FrameSelection, row->object, row->entity);
        }
    }
    return true;
}

bool Outliner::paint_row(const DRAWITEMSTRUCT &item) const {
    if (item.CtlID != list_id) {
        return false;
    }
    const auto dc = item.hDC;
    const auto rect = item.rcItem;
    theme::fill(dc, rect, theme::panel);
    if (const auto row = row_at(static_cast<int>(item.itemID))) {
        const bool selected = (item.itemState & ODS_SELECTED) != 0;
        if (selected) {
            theme::rounded(dc, {rect.left + 3, rect.top + 1, rect.right - 3, rect.bottom - 1}, theme::selected, 8);
            theme::fill(dc, {rect.left + 3, rect.top + 7, rect.left + 5, rect.bottom - 7}, theme::accent);
        }
        const int indent = std::min<int>(std::max(0L, rect.right - rect.left - 132),
                                        static_cast<int>(std::min(row->depth, 12U)) * 11);
        visibility_icon(dc, rect, row->hidden);
        theme::label(dc, body_, {rect.left + 10 + indent, rect.top, rect.left + 30 + indent, rect.bottom}, row->glyph,
                     selected ? theme::accent : theme::muted);
        theme::label(dc, body_, {rect.left + 32 + indent, rect.top, rect.right - visibility_width - 5, rect.bottom},
                     row->name, row->hidden ? theme::muted : theme::text);
    }
    return true;
}

void Outliner::paint_header(HDC dc) const {
    if (IsRectEmpty(&bounds_)) {
        return;
    }
    const auto area = bounds_;
    theme::label(dc, heading_, {area.left + 12, area.top, area.right - 86, area.top + 37}, L"Outliner", theme::text);
    const auto total = std::to_wstring(rows_.size());
    const auto count = visible_rows_.size() == rows_.size() ? total + L" objects"
        : std::to_wstring(visible_rows_.size()) + L" / " + total;
    theme::label(dc, body_, {area.right - 86, area.top, area.right - 12, area.top + 37}, count, theme::muted, DT_RIGHT);
    if (visible_rows_.empty()) {
        theme::label(dc, body_, {area.left + 12, area.top + 78, area.right - 10, area.top + 106},
                     L"No matching objects", theme::muted);
    }
}

void Outliner::context_menu(Row row, POINT anchor) {
    const HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    const auto item = [menu](Action action, const wchar_t *caption) {
        AppendMenuW(menu, MF_STRING, static_cast<unsigned>(action), caption);
    };
    if (row.object >= 0) {
        item(Action::FrameSelection, command_menu_label(Action::FrameSelection).c_str());
    }
    item(Action::ToggleObjectVisibility, row.hidden ? L"Show in viewport\tH" : L"Hide in viewport\tH");
    item(Action::ShowAllObjects, L"Show all objects");
    if (row.object >= 0) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        item(Action::ChooseParent, L"Set parent...");
        item(Action::DeleteObject, command_menu_label(Action::DeleteObject).c_str());
    }
    ClientToScreen(list_, &anchor);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                       anchor.x, anchor.y, 0, parent_, nullptr);
    DestroyMenu(menu);
    if (chosen) {
        const auto action = static_cast<Action>(chosen);
        if (action != Action::ToggleObjectVisibility && action != Action::ShowAllObjects) {
            perform_(Action::SelectObject, row.object, row.entity);
        }
        perform_(action, row.object, row.entity);
    }
}

LRESULT CALLBACK Outliner::list_message(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                      UINT_PTR, DWORD_PTR context) {
    auto &self = *reinterpret_cast<Outliner *>(context);
    const auto current = [&] { return static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0)); };
    if (message == WM_KEYDOWN && (wparam == 'H' || wparam == 'F' || wparam == VK_DELETE) &&
        GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0) {
        if (!(lparam & (1L << 30))) {
            if (const auto row = self.row_at(current())) {
                const auto action = wparam == 'H' ? Action::ToggleObjectVisibility
                                  : wparam == 'F' ? Action::FrameSelection : Action::DeleteObject;
                self.perform_(action, row->object, row->entity);
            }
        }
        return 0;
    }
    if (message == WM_CHAR && GetKeyState(VK_CONTROL) >= 0 &&
        (wparam == L'h' || wparam == L'H' || wparam == L'f' || wparam == L'F')) {
        return 0;
    }
    if (message == WM_CONTEXTMENU && lparam == -1) {
        const auto selected = current();
        RECT rect{};
        if (const auto row = self.row_at(selected); row &&
            SendMessageW(list, LB_GETITEMRECT, selected, reinterpret_cast<LPARAM>(&rect)) != LB_ERR) {
            self.context_menu(*row, {rect.left + theme::space, rect.bottom});
        }
        return 0;
    }
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK || message == WM_RBUTTONUP) {
        const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lparam);
        const auto index = LOWORD(hit);
        RECT rect{};
        if (const auto row = self.row_at(index); row && !HIWORD(hit) &&
            SendMessageW(list, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&rect)) != LB_ERR &&
            PtInRect(&rect, point)) {
            if (message == WM_RBUTTONUP) {
                self.context_menu(*row, point);
                return 0;
            }
            if (point.x >= rect.right - visibility_width) {
                if (message == WM_LBUTTONDOWN) {
                    self.perform_(Action::ToggleObjectVisibility, row->object, row->entity);
                }
                return 0;
            }
        }
    }
    return DefSubclassProc(list, message, wparam, lparam);
}

} // namespace tajs::editor
