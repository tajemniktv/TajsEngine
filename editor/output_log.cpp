#include "editor/output_log.h"

#include "editor/editor_theme.h"
#include "editor/scene_tools.h"

#include <commctrl.h>
#include <uxtheme.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
constexpr wchar_t window_class[] = L"TajsEngineOutputLog";
enum ControlId { Severity = 1, Subsystem, Search, LogList, Follow, Copy, Clear };
constexpr UINT_PTR refresh_timer = 1;
constexpr std::array level_names{L"Debug", L"Info", L"Warning", L"Error"};
constexpr std::array column_names{L"Time (UTC)", L"Severity", L"Subsystem", L"Message"};

bool contains(std::wstring_view text, std::wstring_view query) {
    if (query.empty()) {
        return true;
    }
    for (std::size_t index = 0; index + query.size() <= text.size(); ++index) {
        if (CompareStringOrdinal(text.data() + index, static_cast<int>(query.size()),
                                 query.data(), static_cast<int>(query.size()), TRUE) == CSTR_EQUAL) {
            return true;
        }
    }
    return false;
}

COLORREF level_color(core::LogLevel level) {
    switch (level) {
        case core::LogLevel::Error: return RGB(231, 130, 132);
        case core::LogLevel::Warning: return theme::warning;
        case core::LogLevel::Info: return theme::live;
        default: return theme::muted;
    }
}

void place(HWND control, int x, int y, int width, int height) {
    SetWindowPos(control, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

bool write_clipboard(HWND owner, const std::wstring &text) {
    const auto bytes = (text.size() + 1) * sizeof(wchar_t);
    const auto data = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!data) {
        return false;
    }
    void *buffer = GlobalLock(data);
    if (!buffer) {
        GlobalFree(data);
        return false;
    }
    std::memcpy(buffer, text.c_str(), bytes);
    GlobalUnlock(data);
    bool transferred = false;
    if (OpenClipboard(owner)) {
        transferred = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
        CloseClipboard();
    }
    if (!transferred) {
        GlobalFree(data);
    }
    return transferred;
}
} // namespace

OutputLog::~OutputLog() { close(); }

void OutputLog::create(HWND parent, HFONT body, HFONT heading) {
    const INITCOMMONCONTROLSEX commons{sizeof(commons), ICC_LISTVIEW_CLASSES};
    if (!InitCommonControlsEx(&commons)) {
        throw std::runtime_error("Could not initialize the Output Log controls.");
    }
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW registered{};
    if (!GetClassInfoW(instance, window_class, &registered)) {
        const WNDCLASSW descriptor{.lpfnWndProc = procedure, .hInstance = instance,
                                   .hCursor = LoadCursorW(nullptr, IDC_ARROW), .lpszClassName = window_class};
        if (!RegisterClassW(&descriptor)) {
            throw std::runtime_error("Could not register the Output Log drawer.");
        }
    }
    body_ = body;
    heading_ = heading;
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, window_class, L"Output Log", WS_CHILD | WS_CLIPCHILDREN,
                         0, 0, 0, 0, parent, nullptr, instance, this)) {
        throw std::runtime_error("Could not create the Output Log drawer.");
    }
    try {
        const auto control = [&](const wchar_t *type, const wchar_t *caption, int id, DWORD style) {
            const auto child = CreateWindowExW(0, type, caption, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                                               0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                               instance, nullptr);
            if (!child) {
                throw std::runtime_error("Could not create an Output Log control.");
            }
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(body_), FALSE);
            return child;
        };
        constexpr auto combo_style = CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL;
        severity_ = control(L"COMBOBOX", L"Severity", Severity, combo_style);
        subsystem_ = control(L"COMBOBOX", L"Subsystem", Subsystem, combo_style);
        for (const auto choice : {severity_, subsystem_}) {
            SetWindowTheme(choice, L"", L"");
            SetWindowSubclass(choice, theme::combo_message, 1, 0);
            SendMessageW(choice, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), 22);
            SendMessageW(choice, CB_SETITEMHEIGHT, 0, 24);
        }
        SendMessageW(severity_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"All severities"));
        for (const auto name : level_names) {
            SendMessageW(severity_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        }
        SendMessageW(severity_, CB_SETCURSEL, 0, 0);
        SendMessageW(subsystem_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"All subsystems"));
        SendMessageW(subsystem_, CB_SETCURSEL, 0, 0);
        search_ = control(L"EDIT", L"", Search, ES_AUTOHSCROLL);
        SendMessageW(search_, EM_SETLIMITTEXT, 128, 0);
        SendMessageW(search_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
        SendMessageW(search_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Find in log"));
        SetWindowSubclass(search_, theme::search_message, 1, reinterpret_cast<DWORD_PTR>(L"Find in log"));

        follow_ = control(L"BUTTON", L"Follow", Follow, BS_OWNERDRAW);
        copy_ = control(L"BUTTON", L"Copy", Copy, BS_OWNERDRAW);
        clear_ = control(L"BUTTON", L"Clear", Clear, BS_OWNERDRAW);
        EnableWindow(copy_, FALSE);
        EnableWindow(clear_, FALSE);
        list_ = control(WC_LISTVIEWW, L"Log messages", LogList,
                        LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER);
        SetWindowTheme(list_, L"", L"");
        theme::style_scrollbars(list_);
        SetWindowSubclass(list_, list_input, 1, reinterpret_cast<DWORD_PTR>(this));
        ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        ListView_SetBkColor(list_, theme::canvas);
        ListView_SetTextBkColor(list_, theme::canvas);
        ListView_SetTextColor(list_, theme::text);
        for (int index = 0; index < static_cast<int>(column_names.size()); ++index) {
            LVCOLUMNW column{.mask = LVCF_TEXT | LVCF_WIDTH, .cx = 90,
                            .pszText = const_cast<wchar_t *>(column_names[index])};
            ListView_InsertColumn(list_, index, &column);
        }
    } catch (...) {
        close();
        throw;
    }
}

void OutputLog::close() {
    if (const auto window = std::exchange(window_, nullptr)) {
        KillTimer(window, refresh_timer);
        DestroyWindow(window);
    }
}

void OutputLog::show(bool visible) {
    if (!window_ || visible_ == visible) {
        return;
    }
    visible_ = visible;
    ShowWindow(window_, visible ? SW_SHOWNA : SW_HIDE);
    if (visible) {
        refresh();
        SetTimer(window_, refresh_timer, 150, nullptr);
    } else {
        KillTimer(window_, refresh_timer);
    }
}

void OutputLog::resize() {
    if (!list_) {
        return;
    }
    RECT area{};
    GetClientRect(window_, &area);
    place(follow_, area.right - 179, 7, 59, 24);
    place(copy_, area.right - 115, 7, 49, 24);
    place(clear_, area.right - 61, 7, 51, 24);
    place(severity_, 10, 36, 121, 180);
    place(subsystem_, 138, 36, 144, 300);
    place(search_, 289, 37, std::max(0L, area.right - 299), 24);
    place(list_, 7, 68, std::max(0L, area.right - 14), std::max(0L, area.bottom - 75));
    resize_columns();
}

void OutputLog::resize_columns() {
    RECT area{};
    GetClientRect(list_, &area);
    const bool narrow = area.right < 550;
    const int time = narrow ? 88 : 105;
    const int severity = narrow ? 64 : 78;
    const int subsystem = narrow ? 81 : 111;
    ListView_SetColumnWidth(list_, 0, time);
    ListView_SetColumnWidth(list_, 1, severity);
    ListView_SetColumnWidth(list_, 2, subsystem);
    const int available = static_cast<int>(area.right) - time - severity - subsystem;
    ListView_SetColumnWidth(list_, 3, std::max(available, message_width_));
}

OutputLog::ScrollAnchor OutputLog::anchor() const {
    const auto sequence_at = [&](int index) {
        return index >= 0 && static_cast<std::size_t>(index) < visible_rows_.size()
               ? rows_[visible_rows_[index]].sequence : std::uint64_t{};
    };
    return {sequence_at(ListView_GetTopIndex(list_)), sequence_at(ListView_GetNextItem(list_, -1, LVNI_SELECTED))};
}

void OutputLog::refresh() {
    const auto update = core::read_log_history(revision_);
    if (!update) {
        return;
    }
    const auto previous = anchor();
    std::vector<Row> rows;
    rows.reserve(update->records.size());
    for (const auto &record : update->records) {
        if (record.sequence <= clear_through_) {
            continue;
        }
        auto message = wide(record.message);
        auto display = message;
        std::ranges::replace_if(display, [](wchar_t c) { return c == L'\n' || c == L'\r' || c == L'\t'; }, L' ');
        rows.push_back({record.sequence, record.level, std::format(L"{:%T}", std::chrono::floor<std::chrono::milliseconds>(record.time)),
                        wide(record.subsystem), std::move(message), std::move(display)});
    }
    rows_ = std::move(rows);
    revision_ = update->sequence;
    rebuild_subsystems();
    filter(previous);
}

void OutputLog::rebuild_subsystems() {
    const auto choice = SendMessageW(subsystem_, CB_GETCURSEL, 0, 0);
    const auto current = choice > 0 && static_cast<std::size_t>(choice) <= subsystems_.size() ? subsystems_[choice - 1] : L"";
    std::vector<std::wstring> options;
    options.reserve(rows_.size());
    for (const auto &row : rows_) {
        options.push_back(row.subsystem);
    }
    if (!current.empty()) {
        options.push_back(current);
    }
    std::ranges::sort(options);
    const auto duplicates = std::ranges::unique(options);
    options.erase(duplicates.begin(), duplicates.end());
    if (options == subsystems_) {
        return;
    }
    // Leave an open list alone until the user finishes choosing a subsystem.
    if (SendMessageW(subsystem_, CB_GETDROPPEDSTATE, 0, 0)) {
        return;
    }
    subsystems_ = std::move(options);
    SendMessageW(subsystem_, CB_RESETCONTENT, 0, 0);
    SendMessageW(subsystem_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"All subsystems"));
    int selected = 0;
    for (const auto &option : subsystems_) {
        const auto index = SendMessageW(subsystem_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option.c_str()));
        if (option == current && index >= 0) {
            selected = static_cast<int>(index);
        }
    }
    SendMessageW(subsystem_, CB_SETCURSEL, selected, 0);
}

void OutputLog::filter(ScrollAnchor previous) {
    const auto level = SendMessageW(severity_, CB_GETCURSEL, 0, 0);
    const auto source = SendMessageW(subsystem_, CB_GETCURSEL, 0, 0);
    wchar_t query[129]{};
    GetWindowTextW(search_, query, static_cast<int>(std::size(query)));
    visible_rows_.clear();
    std::size_t longest = 0;
    for (std::size_t index = 0; index < rows_.size(); ++index) {
        const auto &row = rows_[index];
        if ((level <= 0 || static_cast<int>(row.level) == level - 1) &&
            (source <= 0 || row.subsystem == subsystems_[source - 1]) &&
            (contains(row.display, query) || contains(row.subsystem, query))) {
            visible_rows_.push_back(index);
            longest = std::max(longest, row.display.size());
        }
    }
    message_width_ = std::max(120, static_cast<int>(std::min<std::size_t>(longest, 220)) * 7 + 20);

    ListView_SetItemCountEx(list_, static_cast<int>(visible_rows_.size()), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    ListView_SetItemState(list_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    const auto find = [&](std::uint64_t sequence) {
        return std::ranges::lower_bound(visible_rows_, sequence, {}, [&](std::size_t index) { return rows_[index].sequence; });
    };
    const auto selection = find(previous.selection);
    if (selection != visible_rows_.end() && rows_[*selection].sequence == previous.selection) {
        const int row = static_cast<int>(selection - visible_rows_.begin());
        ListView_SetItemState(list_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetSelectionMark(list_, row);
    }
    if (following_ && ListView_GetSelectedCount(list_) == 0) {
        follow_newest();
    } else if (const auto top = find(previous.top); top != visible_rows_.end()) {
        const int first = static_cast<int>(top - visible_rows_.begin());
        RECT rect{};
        if (ListView_GetItemRect(list_, first, &rect, LVIR_BOUNDS)) {
            ListView_Scroll(list_, 0, (first - ListView_GetTopIndex(list_)) * (rect.bottom - rect.top));
        }
    }
    EnableWindow(copy_, ListView_GetSelectedCount(list_) != 0);
    EnableWindow(clear_, !rows_.empty());
    resize_columns();
    InvalidateRect(window_, nullptr, FALSE);
    InvalidateRect(list_, nullptr, FALSE);
}

void OutputLog::follow_newest() {
    if (!visible_rows_.empty()) {
        ListView_EnsureVisible(list_, static_cast<int>(visible_rows_.size()) - 1, FALSE);
    }
}

void OutputLog::copy_selection() {
    const int selected = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
    if (selected >= 0 && static_cast<std::size_t>(selected) < visible_rows_.size()) {
        const auto &row = rows_[visible_rows_[selected]];
        write_clipboard(window_, std::format(L"{}Z [{}] [{}] {}", row.time,
                                           level_names[static_cast<unsigned>(row.level)], row.subsystem, row.message));
    }
}

void OutputLog::clear_view() {
    clear_through_ = revision_;
    rows_.clear();
    visible_rows_.clear();
    rebuild_subsystems();
    filter({});
}

void OutputLog::paint_control(const DRAWITEMSTRUCT &item) const {
    const auto &area = item.rcItem;
    if (item.CtlType == ODT_COMBOBOX) {
        const bool selected = (item.itemState & ODS_SELECTED) != 0;
        theme::fill(item.hDC, area, selected ? theme::selected : theme::field);
        if (item.itemID != static_cast<UINT>(-1)) {
            const auto length = SendMessageW(item.hwndItem, CB_GETLBTEXTLEN, item.itemID, 0);
            if (length >= 0) {
                std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
                SendMessageW(item.hwndItem, CB_GETLBTEXT, item.itemID, reinterpret_cast<LPARAM>(text.data()));
                text.resize(static_cast<std::size_t>(length));
                theme::label(item.hDC, body_, {area.left + 7, area.top, area.right - 4, area.bottom}, text, theme::text);
            }
        }
        return;
    }
    const bool active = item.CtlID == Follow && following_;
    const bool enabled = !(item.itemState & ODS_DISABLED);
    theme::fill(item.hDC, area, theme::panel);
    theme::rounded(item.hDC, area, active ? theme::accent : enabled ? theme::field : theme::panel, 8);
    wchar_t caption[24]{};
    GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));
    theme::label(item.hDC, heading_, area, caption, active ? theme::canvas : enabled ? theme::text : theme::muted, DT_CENTER);
    if (item.itemState & ODS_FOCUS) {
        theme::fill(item.hDC, {area.left + 7, area.bottom - 2, area.right - 7, area.bottom - 1},
                    active ? theme::canvas : theme::accent);
    }
}

LRESULT OutputLog::notify(NMHDR &header) {
    if (header.hwndFrom != list_) {
        return 0;
    }
    if (header.code == LVN_GETDISPINFOW) {
        auto &item = reinterpret_cast<NMLVDISPINFOW &>(header).item;
        if ((item.mask & LVIF_TEXT) && item.iItem >= 0 && static_cast<std::size_t>(item.iItem) < visible_rows_.size()) {
            auto &row = rows_[visible_rows_[item.iItem]];
            switch (item.iSubItem) {
                case 0: item.pszText = row.time.data(); break;
                case 1: item.pszText = const_cast<wchar_t *>(level_names[static_cast<unsigned>(row.level)]); break;
                case 2: item.pszText = row.subsystem.data(); break;
                case 3: item.pszText = row.display.data(); break;
            }
        }
    } else if (header.code == LVN_ITEMCHANGED) {
        EnableWindow(copy_, ListView_GetSelectedCount(list_) != 0);
    } else if (header.code == NM_CUSTOMDRAW) {
        auto &draw = reinterpret_cast<NMLVCUSTOMDRAW &>(header);
        if (draw.nmcd.dwDrawStage == CDDS_PREPAINT) {
            return CDRF_NOTIFYITEMDRAW;
        }
        if (draw.nmcd.dwDrawStage == CDDS_ITEMPREPAINT && draw.nmcd.dwItemSpec < visible_rows_.size()) {
            const auto &row = rows_[visible_rows_[draw.nmcd.dwItemSpec]];
            const auto dc = draw.nmcd.hdc;
            const int item = static_cast<int>(draw.nmcd.dwItemSpec);
            const auto selected = (ListView_GetItemState(list_, item, LVIS_SELECTED) & LVIS_SELECTED) != 0;
            const auto background = selected ? theme::field : (draw.nmcd.dwItemSpec & 1) ? theme::chrome : theme::canvas;
            RECT area{};
            if (!ListView_GetItemRect(list_, item, &area, LVIR_BOUNDS)) {
                return CDRF_DODEFAULT;
            }
            RECT client{};
            GetClientRect(list_, &client);
            theme::fill(dc, {0, area.top, client.right, area.bottom}, background);
            const std::array<std::wstring_view, 4> columns{
                row.time, level_names[static_cast<unsigned>(row.level)], row.subsystem, row.display};
            const auto header_window = ListView_GetHeader(list_);
            POINT origin{};
            MapWindowPoints(header_window, list_, &origin, 1);
            for (int index = 0; index < static_cast<int>(columns.size()); ++index) {
                RECT cell{};
                if (Header_GetItemRect(header_window, index, &cell)) {
                    const auto color = index == 1 ? level_color(row.level) : index == 3 ? theme::text : theme::muted;
                    theme::label(dc, body_, {origin.x + cell.left + 5, area.top, origin.x + cell.right - 3, area.bottom},
                                 columns[index], color);
                }
            }
            return CDRF_SKIPDEFAULT;
        }
    }
    return 0;
}

LRESULT OutputLog::message(HWND window, UINT type, WPARAM wparam, LPARAM lparam) {
    switch (type) {
        case WM_SIZE: resize(); return 0;
        case WM_TIMER:
            if (wparam == refresh_timer && visible_) {
                try {
                    refresh();
                } catch (const std::exception &) {
                    // An unavailable snapshot must not interrupt the editor message pump.
                }
            }
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: {
            const auto dc = reinterpret_cast<HDC>(wparam);
            SetBkColor(dc, theme::field);
            SetTextColor(dc, theme::text);
            SetDCBrushColor(dc, theme::field);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        case WM_DRAWITEM: paint_control(*reinterpret_cast<DRAWITEMSTRUCT *>(lparam)); return TRUE;
        case WM_NOTIFY: return notify(*reinterpret_cast<NMHDR *>(lparam));
        case WM_COMMAND: {
            const auto id = LOWORD(wparam);
            const auto code = HIWORD(wparam);
            if ((id == Severity || id == Subsystem) && code == CBN_SELCHANGE && list_) {
                filter(anchor());
            } else if (id == Subsystem && code == CBN_CLOSEUP) {
                rebuild_subsystems();
            } else if (id == Search && code == EN_CHANGE && list_) {
                filter(anchor());
            } else if (id == Follow && code == BN_CLICKED) {
                following_ = !following_;
                if (following_) {
                    ListView_SetItemState(list_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                    follow_newest();
                }
                InvalidateRect(follow_, nullptr, FALSE);
            } else if (id == Copy && code == BN_CLICKED) {
                copy_selection();
            } else if (id == Clear && code == BN_CLICKED) {
                clear_view();
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const HDC dc = BeginPaint(window, &paint);
            RECT area{};
            GetClientRect(window, &area);
            theme::fill(dc, area, theme::panel);
            theme::label(dc, heading_, {10, 0, 111, 35}, L"Output Log", theme::text);
            const auto count = std::format(L"{} of {} messages", visible_rows_.size(), rows_.size());
            theme::label(dc, body_, {111, 0, area.right - 189, 35}, count, theme::muted);
            EndPaint(window, &paint);
            return 0;
        }
    }
    return DefWindowProcW(window, type, wparam, lparam);
}

LRESULT CALLBACK OutputLog::procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam) {
    if (type == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        auto *self = static_cast<OutputLog *>(create->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto *self = reinterpret_cast<OutputLog *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self && type == WM_NCDESTROY) {
        self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return self && self->window_ == window ? self->message(window, type, wparam, lparam) :
                                             DefWindowProcW(window, type, wparam, lparam);
}

LRESULT CALLBACK OutputLog::list_input(HWND window, UINT type, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR context) {
    auto &self = *reinterpret_cast<OutputLog *>(context);
    if (type == WM_KEYDOWN && wparam == 'C' && GetKeyState(VK_CONTROL) < 0) {
        self.copy_selection();
        return 0;
    }
    if (type == WM_NOTIFY) {
        const auto &header = *reinterpret_cast<const NMHDR *>(lparam);
        if (header.hwndFrom == ListView_GetHeader(window) && header.code == NM_CUSTOMDRAW) {
            const auto &draw = *reinterpret_cast<const NMCUSTOMDRAW *>(lparam);
            if (draw.dwDrawStage == CDDS_PREPAINT) {
                theme::fill(draw.hdc, draw.rc, theme::field);
                return CDRF_NOTIFYITEMDRAW;
            }
            if (draw.dwDrawStage == CDDS_ITEMPREPAINT && draw.dwItemSpec < column_names.size()) {
                theme::fill(draw.hdc, draw.rc, theme::field);
                theme::label(draw.hdc, self.heading_, {draw.rc.left + 7, draw.rc.top, draw.rc.right - 3, draw.rc.bottom},
                             column_names[draw.dwItemSpec], theme::text);
                return CDRF_SKIPDEFAULT;
            }
        }
    }
    return DefSubclassProc(window, type, wparam, lparam);
}

} // namespace tajs::editor
