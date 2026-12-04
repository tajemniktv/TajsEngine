#include "editor/workspace.h"

#include "editor/scene_tools.h"

#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
using namespace renderer;

constexpr COLORREF frame_color = RGB(20, 27, 37);
constexpr COLORREF panel = RGB(27, 36, 49);
constexpr COLORREF control_fill = RGB(36, 49, 65);
constexpr COLORREF line = RGB(53, 68, 86);
constexpr COLORREF text = RGB(232, 239, 246);
constexpr COLORREF muted = RGB(165, 181, 198);
constexpr COLORREF accent = RGB(126, 223, 203);
constexpr COLORREF selected_fill = RGB(40, 74, 78);

constexpr int top = 54;
constexpr int bar = 42;
constexpr int status_height = 29;
constexpr int left = 216;
constexpr int right = 282;
constexpr unsigned outliner_id = 450;
constexpr unsigned output_id = 451;
constexpr unsigned technique_id = 452;
constexpr unsigned exposure_id = 453;
constexpr unsigned field_base = 500;
constexpr UINT_PTR exposure_subclass = 100;

unsigned number(Action action) {
    return static_cast<unsigned>(action);
}

void fill(HDC dc, RECT rect, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void label(HDC dc, HFONT font, RECT rect, std::wstring_view value, COLORREF color, UINT align = DT_LEFT) {
    SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, value.data(), static_cast<int>(value.size()), &rect,
              align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

void place(HWND handle, int x, int y, int width, int height) {
    SetWindowPos(handle, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
}

std::wstring display_number(float value) {
    return std::format(L"{:.6g}", value);
}

COLORREF swatch(DirectX::XMFLOAT3 color) {
    const auto channel = [](float linear) {
        const float srgb = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1 / 2.4f) - 0.055f;
        return static_cast<unsigned>(std::lround(255 * std::clamp(srgb, 0.0f, 1.0f)));
    };
    return RGB(channel(color.x), channel(color.y), channel(color.z));
}

} // namespace

Workspace::Workspace(platform::Window &window) : window_(window) {
    body_ = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                       CLEARTYPE_QUALITY, 0, L"Segoe UI");
    heading_ = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                          CLEARTYPE_QUALITY, 0, L"Segoe UI");
    title_ = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                        CLEARTYPE_QUALITY, 0, L"Segoe UI");
    field_background_ = CreateSolidBrush(control_fill);
    panel_background_ = CreateSolidBrush(panel);

    window_.set_handler([this](UINT type, WPARAM wparam, LPARAM lparam) {
        return message(type, wparam, lparam);
    });
    try {
        button(Action::Open, L"Open");
        button(Action::Save, L"Save");
        button(Action::SaveAs, L"Save as");
        button(Action::Undo, L"Undo");
        button(Action::Redo, L"Redo");
        button(Action::SelectTool, L"Select");
        button(Action::MoveTool, L"Move");
        button(Action::Capture, L"Save PNG");
        button(Action::Inspector, L"Inspector");
        button(Action::Settings, L"Render settings");
        button(Action::AddBox, L"+ Box");
        button(Action::AddColumn, L"+ Column");
        button(Action::DeleteObject, L"Delete object");
        button(Action::OpenColor, L"Base color");
        button(Action::UseCamera, L"Set scene camera");
        button(Action::ToggleOcclusion, L"Ambient occlusion");
        button(Action::ToggleReflections, L"Screen-space reflections");
        button(Action::ToggleTimings, L"Show GPU timings");
        button(Action::ResetSettings, L"Restore defaults");

        output_choice_ = combo(output_id);
        for (const auto output : viewport_outputs) {
            SendMessageW(output_choice_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(outputs[static_cast<unsigned>(output)].name));
        }
        technique_choice_ = combo(technique_id);
        for (const auto &technique : techniques) {
            SendMessageW(technique_choice_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(technique.label));
        }
        exposure_field_ = control(L"EDIT", L"0", exposure_id, ES_AUTOHSCROLL | ES_RIGHT | WS_TABSTOP);
        SendMessageW(exposure_field_, EM_SETLIMITTEXT, 12, 0);
        SendMessageW(exposure_field_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
        SetWindowSubclass(exposure_field_, edit_message, exposure_subclass, reinterpret_cast<DWORD_PTR>(this));

        outliner_ = control(L"LISTBOX", L"", outliner_id, LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
                           LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
        SendMessageW(outliner_, LB_SETITEMHEIGHT, 0, 28);
        for (unsigned index = 0; index < fields_.size(); ++index) {
            HWND field = control(L"EDIT", L"", field_base + index, ES_AUTOHSCROLL | WS_TABSTOP);
            SendMessageW(field, EM_SETLIMITTEXT, index == 0 ? 96 : 24, 0);
            SendMessageW(field, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 6));
            SetWindowSubclass(field, edit_message, index, reinterpret_cast<DWORD_PTR>(this));
            fields_[index] = field;
        }
        ACCEL shortcuts[] = {
            {FVIRTKEY | FCONTROL, 'O', static_cast<WORD>(number(Action::OpenFile))},
            {FVIRTKEY | FCONTROL, 'S', static_cast<WORD>(number(Action::Save))},
            {FVIRTKEY | FCONTROL | FSHIFT, 'S', static_cast<WORD>(number(Action::SaveAs))},
            {FVIRTKEY | FCONTROL, 'Z', static_cast<WORD>(number(Action::Undo))},
            {FVIRTKEY | FCONTROL, 'Y', static_cast<WORD>(number(Action::Redo))},
            {FVIRTKEY | FCONTROL, VK_OEM_COMMA, static_cast<WORD>(number(Action::Settings))},
            {FVIRTKEY, VK_F12, static_cast<WORD>(number(Action::Capture))}
        };
        window_.set_shortcuts(shortcuts);
        sync_panels();
        layout();
    } catch (...) {
        window_.set_handler({});
        DeleteObject(body_);
        DeleteObject(heading_);
        DeleteObject(title_);
        DeleteObject(field_background_);
        DeleteObject(panel_background_);
        throw;
    }
}

Workspace::~Workspace() {
    window_.set_handler({});
    for (unsigned index = 0; index < fields_.size(); ++index) {
        RemoveWindowSubclass(fields_[index], edit_message, index);
    }
    RemoveWindowSubclass(exposure_field_, edit_message, exposure_subclass);
    DeleteObject(body_);
    DeleteObject(heading_);
    DeleteObject(title_);
    DeleteObject(field_background_);
    DeleteObject(panel_background_);
}

HWND Workspace::control(const wchar_t *type, const wchar_t *value, unsigned id, DWORD style) {
    const HWND handle = CreateWindowExW(0, type, value, style | WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                                       window_.handle(), reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
    if (!handle) {
        throw std::runtime_error("Could not create an editor control.");
    }
    SetWindowTheme(handle, L"", L"");
    SendMessageW(handle, WM_SETFONT, reinterpret_cast<WPARAM>(body_), FALSE);
    return handle;
}

HWND Workspace::button(Action action, const wchar_t *value) {
    const auto handle = control(L"BUTTON", value, number(action), BS_OWNERDRAW | WS_TABSTOP);
    buttons_.push_back({action, handle});
    return handle;
}

HWND Workspace::combo(unsigned id) {
    const auto handle = control(L"COMBOBOX", L"", id, CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS |
                                WS_VSCROLL | WS_TABSTOP);
    SendMessageW(handle, CB_SETITEMHEIGHT, 0, 28);
    SendMessageW(handle, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), 26);
    return handle;
}

HWND Workspace::button_handle(Action action) const {
    const auto it = std::ranges::find(buttons_, action, &Button::action);
    return it == buttons_.end() ? nullptr : it->handle;
}

void Workspace::layout() {
    RECT client{};
    GetClientRect(window_.handle(), &client);
    if (client.right < left + right + 100 || client.bottom < 350) {
        return;
    }
    center_ = {left, top + bar, client.right - right, client.bottom - status_height - bar};
    place(window_.viewport(), center_.left, center_.top, center_.right - center_.left,
          center_.bottom - center_.top);
    const auto top_button = [&](Action action, int x, int width) {
        place(button_handle(action), x, 11, width, 32);
    };
    top_button(Action::Open, 140, 63);
    top_button(Action::Save, 208, 61);
    top_button(Action::SaveAs, 274, 70);
    top_button(Action::Undo, 360, 59);
    top_button(Action::Redo, 424, 59);
    const int tools_x = std::max(510, static_cast<int>(client.right / 2) - 68);
    top_button(Action::SelectTool, tools_x, 63);
    top_button(Action::MoveTool, tools_x + 68, 63);
    place(button_handle(Action::AddBox), 14, top + 43, 83, 29);
    place(button_handle(Action::AddColumn), 103, top + 43, 99, 29);
    place(outliner_, 8, top + 82, left - 16, client.bottom - status_height - top - 118);
    place(button_handle(Action::DeleteObject), 14, client.bottom - status_height - 34, left - 28, 26);

    const int side = center_.right + 15;
    place(button_handle(Action::Inspector), side, top + 7, 102, 28);
    place(button_handle(Action::Settings), side + 108, top + 7, 144, 28);
    place(fields_[0], side, top + 92, right - 30, 29);
    for (int axis = 0; axis < 3; ++axis) {
        place(fields_[1 + axis], side + axis * 86, top + (selection_ == light_selection ? 126 : 176), 80, 29);
        place(fields_[4 + axis], side + axis * 86, top + 256, 80, 29);
    }
    place(button_handle(Action::OpenColor), side, top + 321, right - 30, 32);
    place(fields_[static_cast<unsigned>(Field::Roughness)], side, top + 381, 122, 29);
    place(fields_[static_cast<unsigned>(Field::Metallic)], side + 130, top + 381, 122, 29);
    place(button_handle(Action::UseCamera), side, client.bottom - status_height - 45, right - 30, 30);

    const int pass_y = center_.bottom + 6;
    place(output_choice_, left + 68, pass_y, 186, 240);
    place(button_handle(Action::Capture), center_.right - 108, pass_y, 93, 30);
    place(technique_choice_, side, top + 106, right - 30, 160);
    place(button_handle(Action::ToggleOcclusion), side, top + 153, right - 30, 32);
    place(button_handle(Action::ToggleReflections), side, top + 191, right - 30, 32);
    place(exposure_field_, side + 164, top + 284, 88, 29);
    place(button_handle(Action::ToggleTimings), side, top + 327, right - 30, 32);
    place(button_handle(Action::ResetSettings), side, client.bottom - status_height - 45, right - 30, 30);
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

std::optional<LRESULT> Workspace::message(UINT type, WPARAM wparam, LPARAM lparam) {
    switch (type) {
        case WM_CLOSE:
            events_.push_back({Action::Close});
            return 0;
        case WM_SIZE:
            layout();
            return std::nullopt;
        case WM_PAINT:
            paint();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: {
            const auto context = reinterpret_cast<HDC>(wparam);
            SetTextColor(context, text);
            SetBkColor(context, type == WM_CTLCOLOREDIT ? control_fill : panel);
            return reinterpret_cast<LRESULT>(type == WM_CTLCOLOREDIT ? field_background_ : panel_background_);
        }
        case WM_DRAWITEM:
            paint_control(*reinterpret_cast<const DRAWITEMSTRUCT *>(lparam));
            return TRUE;
        case WM_COMMAND: {
            const unsigned command = LOWORD(wparam);
            const unsigned notice = HIWORD(wparam);
            if (command == outliner_id && notice == LBN_SELCHANGE) {
                const auto row = static_cast<int>(SendMessageW(outliner_, LB_GETCURSEL, 0, 0));
                events_.push_back({Action::SelectObject, row == 0 ? light_selection : row - 1});
            } else if ((command == output_id || command == technique_id) && notice == CBN_SELCHANGE) {
                const auto combo_handle = reinterpret_cast<HWND>(lparam);
                const auto row = static_cast<int>(SendMessageW(combo_handle, CB_GETCURSEL, 0, 0));
                if (row >= 0) {
                    events_.push_back({command == output_id ? Action::SetOutput : Action::SetTechnique, row});
                }
            } else if (command == exposure_id && notice == EN_KILLFOCUS) {
                wchar_t value[32]{};
                GetWindowTextW(exposure_field_, value, static_cast<int>(std::size(value)));
                events_.push_back({Action::CommitExposure, 0, value});
            } else if (command >= field_base && command < field_base + fields_.size()) {
                if (notice == EN_KILLFOCUS) {
                    const auto field = reinterpret_cast<HWND>(lparam);
                    wchar_t value[128]{};
                    GetWindowTextW(field, value, static_cast<int>(std::size(value)));
                    events_.push_back({Action::CommitField, static_cast<int>(command - field_base), value});
                }
            } else if (notice <= 1) {
                const HWND focused = GetFocus();
                if (notice == 1 && (focused == exposure_field_ || std::ranges::find(fields_, focused) != fields_.end())) {
                    if (command == number(Action::Undo)) {
                        SendMessageW(focused, EM_UNDO, 0, 0);
                        return 0;
                    }
                    SetFocus(window_.viewport());
                }
                events_.push_back({static_cast<Action>(command)});
            }
            return 0;
        }
        default:
            return std::nullopt;
    }
}

void Workspace::paint() {
    PAINTSTRUCT paint_info{};
    const HDC dc = BeginPaint(window_.handle(), &paint_info);
    RECT client{};
    GetClientRect(window_.handle(), &client);
    fill(dc, client, frame_color);
    fill(dc, {0, top, left, client.bottom - status_height}, panel);
    fill(dc, {center_.right, top, client.right, client.bottom - status_height}, panel);
    fill(dc, {0, top - 1, client.right, top}, line);
    fill(dc, {left - 1, top, left, client.bottom - status_height}, line);
    fill(dc, {center_.right, top, center_.right + 1, client.bottom - status_height}, line);
    fill(dc, {0, client.bottom - status_height, client.right, client.bottom - status_height + 1}, line);
    fill(dc, {16, 16, 19, 38}, accent);
    label(dc, title_, {28, 0, 129, top}, L"TajsEngine", text);
    label(dc, heading_, {15, top, 84, top + bar}, L"Scene", text);
    label(dc, body_, {85, top, left - 14, top + bar}, std::to_wstring(count_) + L" objects", muted, DT_RIGHT);

    label(dc, heading_, {left + 15, top, center_.right - 328, center_.top}, scene_name_, text);
    label(dc, body_, {center_.right - 323, top, center_.right - 111, center_.top},
          frame_.output == Output::Lighting ? L"Live viewport" : outputs[static_cast<unsigned>(frame_.output)].label,
          accent, DT_RIGHT);
    label(dc, body_, {center_.right - 106, top, center_.right - 15, center_.top}, timing_label_, muted, DT_RIGHT);
    const int side = center_.right + 15;
    label(dc, heading_, {left + 15, center_.bottom, left + 64, center_.bottom + bar}, L"Output", muted);
    fill(dc, {side, top + bar, client.right - 15, top + bar + 1}, line);
    if (settings_panel_) {
        label(dc, heading_, {side, top + 54, client.right - 15, top + 82}, L"Lighting", text);
        label(dc, body_, {side, top + 81, client.right - 15, top + 105}, L"Shadow technique", muted);
        fill(dc, {side, top + 239, client.right - 15, top + 240}, line);
        label(dc, heading_, {side, top + 248, client.right - 15, top + 276}, L"Display", text);
        label(dc, body_, {side, top + 284, side + 160, top + 313}, L"Exposure (EV)", muted);
    } else if (selection_ == no_selection) {
        label(dc, heading_, {side, top + 52, client.right - 15, top + 76}, L"No selection", text);
        label(dc, body_, {side, top + 79, client.right - 15, top + 103}, L"Pick an object in the viewport or scene.", muted);
    } else {
        label(dc, heading_, {side, top + 52, client.right - 15, top + 80}, object_kind_, accent);
        const int position_y = top + (selection_ == light_selection ? 81 : 131);
        label(dc, heading_, {side, position_y, client.right - 15, position_y + 25},
              selection_ == light_selection ? L"Direction toward the light" : L"Position (m)", text);
        if (selection_ >= 0) {
            label(dc, heading_, {side, top + 213, client.right - 15, top + 236}, L"Dimensions (m)", text);
            label(dc, heading_, {side, top + 293, client.right - 15, top + 317}, L"Material", text);
            label(dc, body_, {side, top + 359, side + 122, top + 380}, L"Roughness", muted);
            label(dc, body_, {side + 130, top + 359, client.right - 15, top + 380}, L"Metallic", muted);
            const bool column = columns_[selection_];
            for (int axis = 0; axis < (column ? 2 : 3); ++axis) {
                const wchar_t *dimensions[] = {column ? L"Radius" : L"Width", L"Height", L"Depth"};
                label(dc, body_, {side + axis * 86, top + 234, side + axis * 86 + 80, top + 254}, dimensions[axis], muted);
            }
        }
        const int axis_y = top + (selection_ == light_selection ? 103 : 153);
        for (int axis = 0; axis < 3; ++axis) {
            label(dc, body_, {side + axis * 86, axis_y, side + axis * 86 + 80, axis_y + 21},
                  std::wstring(1, L"XYZ"[axis]), muted);
        }
    }
    const auto hint = move_tool_ ? L"Drag an object to move it on XZ" : L"Select in the viewport or scene";
    const auto info = status_.empty() ? std::wstring(hint) : status_;
    label(dc, body_, {14, client.bottom - status_height, client.right / 2 + 70, client.bottom}, info, muted);
    label(dc, body_, {client.right / 2 + 75, client.bottom - status_height, client.right - 15, client.bottom},
          L"Right-drag to look   /   WASD to fly   /   Q E for height", muted, DT_RIGHT);
    EndPaint(window_.handle(), &paint_info);
}

void Workspace::paint_control(const DRAWITEMSTRUCT &item) const {
    const HDC dc = item.hDC;
    if (item.CtlID == outliner_id) {
        fill(dc, item.rcItem, (item.itemState & ODS_SELECTED) ? selected_fill : panel);
        if (item.itemID == static_cast<UINT>(-1)) {
            return;
        }
        const LRESULT length = SendMessageW(outliner_, LB_GETTEXTLEN, item.itemID, 0);
        if (length < 0) {
            return;
        }
        std::wstring value(static_cast<std::size_t>(length) + 1, L'\0');
        SendMessageW(outliner_, LB_GETTEXT, item.itemID, reinterpret_cast<LPARAM>(value.data()));
        value.resize(static_cast<std::size_t>(length));
        const auto rect = item.rcItem;
        const bool column = item.itemID > 0 && item.itemID - 1 < columns_.size() && columns_[item.itemID - 1];
        const auto glyph = item.itemID == 0 ? L"\u2600" : column ? L"\u25CB" : L"\u25A1";
        label(dc, body_, {rect.left + 10, rect.top, rect.left + 30, rect.bottom}, glyph,
              (item.itemState & ODS_SELECTED) ? accent : muted);
        label(dc, body_, {rect.left + 32, rect.top, rect.right - 5, rect.bottom}, value, text);
    } else if (item.CtlID == output_id || item.CtlID == technique_id) {
        const auto combo_handle = item.hwndItem;
        const auto rect = item.rcItem;
        const auto chosen = item.itemState & ODS_SELECTED;
        fill(dc, rect, chosen ? selected_fill : control_fill);
        if (item.itemID != static_cast<UINT>(-1)) {
            wchar_t value[128]{};
            SendMessageW(combo_handle, CB_GETLBTEXT, item.itemID, reinterpret_cast<LPARAM>(value));
            label(dc, body_, {rect.left + 8, rect.top, rect.right - 5, rect.bottom}, value, text);
        }
    } else {
        const auto action = static_cast<Action>(item.CtlID);
        const bool toggle = action == Action::ToggleOcclusion || action == Action::ToggleReflections ||
                            action == Action::ToggleTimings;
        const bool toggled = action == Action::ToggleOcclusion ? frame_.ambient_occlusion
                           : action == Action::ToggleReflections ? frame_.screen_reflections : gpu_timings_;
        const bool active = action == (move_tool_ ? Action::MoveTool : Action::SelectTool) ||
                            action == (settings_panel_ ? Action::Settings : Action::Inspector);
        const bool enabled = !(item.itemState & ODS_DISABLED);
        const auto rect = item.rcItem;
        fill(dc, rect, active ? accent : line);
        fill(dc, {rect.left + 1, rect.top + 1, rect.right - 1, rect.bottom - 1},
             active || (item.itemState & ODS_SELECTED) ? selected_fill : enabled ? control_fill : frame_color);
        if (action == Action::OpenColor) {
            fill(dc, {rect.left + 9, rect.top + 7, rect.left + 39, rect.bottom - 7}, color_);
        }
        wchar_t value[64]{};
        GetWindowTextW(item.hwndItem, value, static_cast<int>(std::size(value)));
        if (toggle) {
            label(dc, body_, {rect.left + 10, rect.top, rect.right - 51, rect.bottom}, value, text);
            label(dc, heading_, {rect.right - 45, rect.top, rect.right - 10, rect.bottom},
                  toggled ? L"On" : L"Off", toggled ? accent : muted, DT_RIGHT);
        } else {
            label(dc, heading_, rect, value, active ? accent : enabled ? text : muted, DT_CENTER);
        }
    }
    if (item.itemState & ODS_FOCUS) {
        RECT focus = item.rcItem;
        InflateRect(&focus, -3, -3);
        DrawFocusRect(dc, &focus);
    }
}

std::vector<Event> Workspace::take_events() {
    return std::exchange(events_, {});
}

void Workspace::set_scene(const SceneDocument &document) {
    const auto scroll = SendMessageW(outliner_, LB_GETTOPINDEX, 0, 0);
    SendMessageW(outliner_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(outliner_, LB_RESETCONTENT, 0, 0);
    SendMessageW(outliner_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Directional light"));
    columns_.clear();
    count_ = static_cast<unsigned>(document.objects.size());
    unsigned index = 0;
    for (const auto &object : document.objects) {
        columns_.push_back(object.shape == Shape::Column);
        ++index;
        const auto value = object.name.empty() ? (columns_.back() ? L"Column " : L"Box ") + std::to_wstring(index)
                                               : wide(object.name);
        SendMessageW(outliner_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value.c_str()));
    }
    SendMessageW(outliner_, LB_SETTOPINDEX, scroll, 0);
    SendMessageW(outliner_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(outliner_, nullptr, TRUE);
}

void Workspace::set_field(Field id, const std::wstring &value, bool visible) {
    const auto field = fields_[static_cast<unsigned>(id)];
    if (GetFocus() != field) {
        SetWindowTextW(field, value.c_str());
    }
    field_visible_[static_cast<unsigned>(id)] = visible;
    ShowWindow(field, visible && !settings_panel_ ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void Workspace::set_inspector(const SceneDocument &document, int selection) {
    selection_ = selection;
    SendMessageW(outliner_, LB_SETCURSEL, selection == light_selection ? 0 : selection < 0 ? -1 : selection + 1, 0);
    const auto *object = selection >= 0 ? &document.objects[selection] : nullptr;
    const auto position = object ? object->position : document.direction_to_light;
    const auto size = object ? object->size : DirectX::XMFLOAT3{};
    const bool box = object && object->shape == Shape::Box;
    object_kind_ = selection == light_selection ? L"Directional light" : box ? L"Box" : L"Column";
    set_field(Field::Name, object ? wide(object->name) : L"", object != nullptr);
    set_field(Field::X, display_number(position.x), selection != no_selection);
    set_field(Field::Y, display_number(position.y), selection != no_selection);
    set_field(Field::Z, display_number(position.z), selection != no_selection);
    set_field(Field::Width, display_number(size.x), object != nullptr);
    set_field(Field::Height, display_number(size.y), object != nullptr);
    set_field(Field::Depth, display_number(size.z), box);
    set_field(Field::Roughness, object ? display_number(object->material.roughness) : L"", object != nullptr);
    set_field(Field::Metallic, object ? display_number(object->material.metallic) : L"", object != nullptr);
    color_ = object ? swatch(object->material.base_color) : 0;
    ShowWindow(button_handle(Action::OpenColor), object && !settings_panel_ ? SW_SHOWNOACTIVATE : SW_HIDE);
    EnableWindow(button_handle(Action::DeleteObject), object != nullptr);
    layout();
    InvalidateRect(button_handle(Action::OpenColor), nullptr, FALSE);
}

void Workspace::set_view(std::wstring scene_name, bool dirty, bool move_tool, bool can_undo, bool can_redo,
                         FrameOptions frame, bool gpu_timings) {
    scene_name_ = std::move(scene_name);
    move_tool_ = move_tool;
    frame_ = frame;
    gpu_timings_ = gpu_timings;
    const std::wstring caption = scene_name_ + (dirty ? L" *" : L"");
    window_.title(caption + L" - TajsEngine");
    EnableWindow(button_handle(Action::Undo), can_undo);
    EnableWindow(button_handle(Action::Redo), can_redo);
    const auto selected_output = std::ranges::find(viewport_outputs, frame_.output);
    SendMessageW(output_choice_, CB_SETCURSEL, selected_output - viewport_outputs.begin(), 0);
    SendMessageW(technique_choice_, CB_SETCURSEL, static_cast<unsigned>(frame_.technique), 0);
    if (GetFocus() != exposure_field_) {
        SetWindowTextW(exposure_field_, display_number(frame_.exposure_ev).c_str());
    }
    if (!gpu_timings_) {
        timing_label_.clear();
    }
    for (const auto &item : buttons_) {
        InvalidateRect(item.handle, nullptr, FALSE);
    }
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::set_status(std::wstring value) {
    status_ = std::move(value);
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::set_timings(const PassTimings &timings) {
    if (!gpu_timings_) {
        return;
    }
    const auto &values = timings.milliseconds;
    const double duration = frame_.output == Output::Lighting ? std::accumulate(values.begin(), values.end(), 0.0)
        : timings.stage(outputs[static_cast<unsigned>(frame_.output)].stage);
    const auto label = std::format(L"GPU {:.2f} ms", duration);
    if (timing_label_ != label) {
        timing_label_ = label;
        const RECT region{center_.right - 106, top, center_.right, center_.top};
        InvalidateRect(window_.handle(), &region, FALSE);
    }
}

void Workspace::show_settings(bool show) {
    if (settings_panel_ == show) {
        return;
    }
    settings_panel_ = show;
    sync_panels();
    InvalidateRect(button_handle(Action::Inspector), nullptr, FALSE);
    InvalidateRect(button_handle(Action::Settings), nullptr, FALSE);
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::sync_panels() {
    for (unsigned index = 0; index < fields_.size(); ++index) {
        ShowWindow(fields_[index], !settings_panel_ && field_visible_[index] ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    ShowWindow(button_handle(Action::UseCamera), settings_panel_ ? SW_HIDE : SW_SHOWNOACTIVATE);
    ShowWindow(button_handle(Action::OpenColor), !settings_panel_ && selection_ >= 0 ? SW_SHOWNOACTIVATE : SW_HIDE);
    const int settings_visibility = settings_panel_ ? SW_SHOWNOACTIVATE : SW_HIDE;
    ShowWindow(technique_choice_, settings_visibility);
    ShowWindow(exposure_field_, settings_visibility);
    for (const auto action : {Action::ToggleOcclusion, Action::ToggleReflections, Action::ToggleTimings,
                              Action::ResetSettings}) {
        ShowWindow(button_handle(action), settings_visibility);
    }
}

void Workspace::show_open_menu() {
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, number(Action::OpenFile), L"Open scene...");
    AppendMenuW(menu, MF_STRING, number(Action::NewScene), L"New scene");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, number(Action::Courtyard), L"Courtyard");
    AppendMenuW(menu, MF_STRING, number(Action::Fixture), L"Shadow fixture");
    RECT source{};
    GetWindowRect(button_handle(Action::Open), &source);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, source.left, source.bottom,
                                       0, window_.handle(), nullptr);
    DestroyMenu(menu);
    if (chosen) {
        events_.push_back({static_cast<Action>(chosen)});
    }
}

std::optional<DirectX::XMFLOAT3> Workspace::pick_color(DirectX::XMFLOAT3 current) {
    static COLORREF palette[16]{};
    CHOOSECOLORW choice{};
    choice.lStructSize = sizeof(choice);
    choice.hwndOwner = window_.handle();
    choice.rgbResult = swatch(current);
    choice.lpCustColors = palette;
    choice.Flags = CC_RGBINIT | CC_FULLOPEN;
    if (!ChooseColorW(&choice)) {
        return std::nullopt;
    }
    const auto channel = [](unsigned value) {
        const float srgb = static_cast<float>(value) / 255;
        return srgb <= 0.04045f ? srgb / 12.92f : std::pow((srgb + 0.055f) / 1.055f, 2.4f);
    };
    return DirectX::XMFLOAT3{channel(GetRValue(choice.rgbResult)), channel(GetGValue(choice.rgbResult)),
                            channel(GetBValue(choice.rgbResult))};
}

LRESULT CALLBACK Workspace::edit_message(HWND field, UINT type, WPARAM wparam, LPARAM lparam, UINT_PTR id,
                                         DWORD_PTR context) {
    auto &workspace = *reinterpret_cast<Workspace *>(context);
    if (type == WM_KEYDOWN && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
        if (wparam == VK_ESCAPE) {
            workspace.events_.push_back({id == exposure_subclass ? Action::CancelExposure : Action::CancelField,
                                         static_cast<int>(id)});
        }
        SetFocus(workspace.window_.viewport());
        return 0;
    }
    if (type == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
        return 0;
    }
    if (type == WM_NCDESTROY) {
        RemoveWindowSubclass(field, edit_message, id);
    }
    return DefSubclassProc(field, type, wparam, lparam);
}

} // namespace tajs::editor
