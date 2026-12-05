#include "editor/material_inspector.h"

#include "editor/editor_theme.h"
#include "engine/platform/window_appearance.h"
#include "engine/scene/units.h"

#include <commctrl.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <format>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
using scene::MaterialProperty;
using scene::MaterialPropertyKind;

constexpr wchar_t window_class[] = L"TajsEngineMaterialInspector";
constexpr int first_control = 700;
constexpr int component_slots = 3;
constexpr int field_height = theme::control_height - 2;
constexpr int section_height = field_height;
constexpr int row_height = field_height + theme::space_small;
constexpr int stacked_row_height = field_height + row_height;
constexpr int field_gap = theme::space_small;
constexpr int rail_gap = theme::space;

struct Section {
    MaterialPage page;
    const wchar_t *label;
    MaterialProperty first, last;
};

using enum MaterialPage;
using enum MaterialProperty;
constexpr Section sections[]{
    {Surface, L"Base surface", BaseColor, Emission},
    {Surface, L"Coverage and maps", Opacity, DoubleSided},
    {Surface, L"Lighting", Unlit, Unlit},
    {Optics, L"Reflection", IndexOfRefraction, SpecularColor},
    {Optics, L"Clear coat", Coat, CoatNormalScale},
    {Optics, L"Sheen", SheenColor, SheenRoughness},
    {Optics, L"Transmission", Transmission, Dispersion},
    {Textures, L"Base surface", BaseColorTexture, EmissiveTexture},
    {Textures, L"Reflection and clear coat", SpecularTexture, CoatNormalTexture},
    {Textures, L"Sheen", SheenColorTexture, SheenRoughnessTexture},
    {Textures, L"Transmission", TransmissionTexture, DiffuseTransmissionColorTexture},
};

constexpr auto index(MaterialProperty property) {
    return static_cast<unsigned>(property);
}

constexpr bool stacked(MaterialPropertyKind kind) {
    return kind == MaterialPropertyKind::Color || kind == MaterialPropertyKind::Texture;
}

std::wstring number_text(float value) {
    return std::format(L"{:.6g}", value);
}

std::wstring field_text(HWND field) {
    wchar_t value[32]{};
    GetWindowTextW(field, value, static_cast<int>(std::size(value)));
    return value;
}

std::wstring texture_caption(const scene::SceneObject &object, MaterialProperty property) {
    const auto &source = scene::material_texture_source(object, property);
    if (!source.empty()) {
        return source.filename().wstring();
    }
    return scene::material_texture(object, property).image ? L"Inherited from glTF" : L"Choose image...";
}
} // namespace

MaterialInspector::~MaterialInspector() {
    close();
}

void MaterialInspector::open(HWND parent, HWND focus_target, HFONT body, HFONT heading, Edit edit) {
    focus_target_ = focus_target;
    body_ = body;
    heading_ = heading;
    edit_ = std::move(edit);
    edit_background_ = CreateSolidBrush(theme::field);
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW registered{};
    if (!GetClassInfoW(instance, window_class, &registered)) {
        WNDCLASSW descriptor{};
        descriptor.lpfnWndProc = procedure;
        descriptor.hInstance = instance;
        descriptor.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        descriptor.lpszClassName = window_class;
        if (!RegisterClassW(&descriptor)) {
            throw std::runtime_error("Could not register the material inspector.");
        }
    }
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, window_class, L"Material properties",
                              WS_CHILD | WS_CLIPCHILDREN | WS_VSCROLL,
                              0, 0, 0, 0, parent, nullptr, instance, this);
    if (!window_) {
        throw std::runtime_error("Could not create the material inspector.");
    }
    // Creation order also defines the tab order.
    for (const auto &section : sections) {
        for (auto slot = index(section.first); slot <= index(section.last); ++slot) {
            const auto kind = scene::material_properties[slot].kind;
            const bool editable = kind == MaterialPropertyKind::Number || kind == MaterialPropertyKind::Color;
            const DWORD style = editable ? ES_AUTOHSCROLL | ES_RIGHT : BS_OWNERDRAW | BS_NOTIFY;
            const unsigned count = kind == MaterialPropertyKind::Color ? component_slots : 1;
            for (unsigned channel = 0; channel < count; ++channel) {
                const auto id = first_control + slot * component_slots + channel;
                const auto control = CreateWindowExW(0, editable ? L"EDIT" : L"BUTTON", L"",
                                                      WS_CHILD | WS_TABSTOP | style, 0, 0, 0, 0, window_,
                                                      reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
                if (!control) {
                    throw std::runtime_error("Could not create a material property control.");
                }
                SetWindowTheme(control, L"", L"");
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(body_), FALSE);
                rows_[slot].controls[channel] = control;
                if (editable) {
                    SendMessageW(control, EM_SETLIMITTEXT, 24, 0);
                    SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(5, 6));
                    SetWindowSubclass(control, edit_procedure, id, reinterpret_cast<DWORD_PTR>(this));
                }
            }
        }
    }
    theme::style_scrollbars(window_);
}

void MaterialInspector::close() {
    if (window_) {
        refreshing_ = true;
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (edit_background_) {
        DeleteObject(edit_background_);
        edit_background_ = nullptr;
    }
}

HWND MaterialInspector::property_control(MaterialProperty property) const {
    return rows_.at(index(property)).controls[0];
}

void MaterialInspector::set_object(const scene::SceneObject *object, bool always_meters) {
    const auto entity = object ? object->id : 0;
    const bool selection_changed = entity_ != entity;
    refreshing_ = true;
    if (selection_changed && IsChild(window_, GetFocus())) {
        SetFocus(focus_target_);
    }
    entity_ = entity;
    for (unsigned slot = 0; slot < rows_.size(); ++slot) {
        const auto property = static_cast<MaterialProperty>(slot);
        const auto &metadata = scene::material_properties[slot];
        auto &row = rows_[slot];
        row.enabled = object && scene::material_property_available(*object, property);
        row.overridden = row.enabled && scene::material_overridden(*object, property);
        std::array<std::wstring, 3> values;
        if (metadata.kind == MaterialPropertyKind::Texture) {
            values[0] = row.enabled ? texture_caption(*object, property) : L"No compatible UVs";
        } else if (row.enabled) {
            const auto value = scene::material_property_value(*object, property);
            if (const auto number = std::get_if<float>(&value)) {
                values[0] = metadata.unit == scene::MaterialPropertyUnit::Meters
                          ? scene::format_distance_meters(*number, always_meters) : number_text(*number);
            } else if (const auto color = std::get_if<DirectX::XMFLOAT3>(&value)) {
                values = {number_text(color->x), number_text(color->y), number_text(color->z)};
            } else {
                row.toggle = std::get<bool>(value);
                values[0] = row.toggle ? L"On" : L"Off";
            }
        }
        for (unsigned channel = 0; channel < row.controls.size(); ++channel) {
            const auto control = row.controls[channel];
            if (!control) {
                break;
            }
            if (selection_changed || row.values[channel] != values[channel]) {
                SetWindowTextW(control, values[channel].c_str());
            } else if (control != GetFocus() && metadata.kind != MaterialPropertyKind::Texture &&
                       metadata.kind != MaterialPropertyKind::Toggle && field_text(control) != values[channel]) {
                // Reformat an accepted edit, or restore a rejected one, after the editor publishes its result.
                SetWindowTextW(control, values[channel].c_str());
            }
            EnableWindow(control, row.enabled);
        }
        row.values = std::move(values);
    }
    refreshing_ = false;
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void MaterialInspector::set_page(MaterialPage page) {
    if (page_ == page) {
        return;
    }
    page_ = page;
    wheel_remaining_ = 0;
    arrange();
}

void MaterialInspector::arrange() {
    if (arranging_) {
        return;
    }
    arranging_ = true;
    content_height_ = 0;
    for (const auto &section : sections) {
        if (section.page == page_) {
            content_height_ += section_height;
            for (auto slot = index(section.first); slot <= index(section.last); ++slot) {
                content_height_ += stacked(scene::material_properties[slot].kind) ? stacked_row_height : row_height;
            }
        }
    }
    RECT area{};
    GetClientRect(window_, &area);
    const int page_height = std::max(1, static_cast<int>(area.bottom));
    auto &offset = scroll_positions_[static_cast<unsigned>(page_)];
    offset = std::clamp(offset, 0, std::max(0, content_height_ - page_height));
    SCROLLINFO range{sizeof(range), SIF_RANGE | SIF_PAGE | SIF_POS, 0, content_height_ - 1,
                     static_cast<UINT>(page_height), offset, 0};
    SetScrollInfo(window_, SB_VERT, &range, TRUE);
    GetClientRect(window_, &area);
    const int end = std::max(1, static_cast<int>(area.right) - rail_gap);
    const int value_width = std::min(108, end / 3);
    int y = -offset;
    for (const auto &section : sections) {
        const bool on_page = section.page == page_;
        if (on_page) {
            y += section_height;
        }
        for (auto slot = index(section.first); slot <= index(section.last); ++slot) {
            auto &row = rows_[slot];
            const auto kind = scene::material_properties[slot].kind;
            const bool wide_row = stacked(kind);
            if (on_page) {
                row.label = {0, y, wide_row ? end : end - value_width - field_gap, y + field_height};
            }
            const int channel_width = (end - 2 * field_gap) / component_slots;
            for (unsigned channel = 0; channel < row.controls.size(); ++channel) {
                const auto control = row.controls[channel];
                if (!control) {
                    break;
                }
                if (on_page) {
                    const bool color = kind == MaterialPropertyKind::Color;
                    const int prefix = color ? 14 : 0;
                    const int x = color ? (channel_width + field_gap) * static_cast<int>(channel) + prefix
                                        : wide_row ? 0 : end - value_width;
                    const int width = color ? channel_width - prefix : wide_row ? end : value_width;
                    SetWindowPos(control, nullptr, x, y + (wide_row ? field_height : 0), std::max(0, width),
                                 field_height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                } else if (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) {
                    ShowWindow(control, SW_HIDE);
                }
            }
            if (on_page) {
                y += wide_row ? stacked_row_height : row_height;
            }
        }
    }
    arranging_ = false;
    InvalidateRect(window_, nullptr, FALSE);
}

void MaterialInspector::scroll(int offset) {
    RECT area{};
    GetClientRect(window_, &area);
    auto &position = scroll_positions_[static_cast<unsigned>(page_)];
    offset = std::clamp(offset, 0, std::max(0, content_height_ - static_cast<int>(area.bottom)));
    if (offset != position) {
        position = offset;
        arrange();
    }
}

void MaterialInspector::reveal(HWND field) {
    RECT area{};
    RECT bounds{};
    GetClientRect(window_, &area);
    GetWindowRect(field, &bounds);
    MapWindowPoints(nullptr, window_, reinterpret_cast<POINT *>(&bounds), 2);
    const auto &row = rows_[(GetDlgCtrlID(field) - first_control) / component_slots];
    const int position = scroll_positions_[static_cast<unsigned>(page_)];
    if (row.label.top < 0) {
        scroll(position + row.label.top);
    } else if (bounds.bottom > area.bottom) {
        scroll(position + bounds.bottom - area.bottom);
    }
}

void MaterialInspector::paint(HDC dc) const {
    RECT area{};
    GetClientRect(window_, &area);
    theme::fill(dc, area, theme::panel);
    const int end = std::max(1, static_cast<int>(area.right) - rail_gap);
    int y = -scroll_positions_[static_cast<unsigned>(page_)];
    for (const auto &section : sections) {
        if (section.page != page_) {
            continue;
        }
        theme::label(dc, heading_, {0, y, end, y + section_height - 2}, section.label, theme::text);
        y += section_height;
        for (auto slot = index(section.first); slot <= index(section.last); ++slot) {
            const auto &metadata = scene::material_properties[slot];
            const auto &row = rows_[slot];
            const auto caption = metadata.unit == scene::MaterialPropertyUnit::Luminance
                               ? std::wstring(metadata.label) + L" (cd/m\u00B2)" : std::wstring(metadata.label);
            theme::label(dc, body_, row.label, caption, row.overridden ? theme::accent : theme::muted);
            if (metadata.kind == MaterialPropertyKind::Color) {
                const int channel_pitch = (end - 2 * field_gap) / component_slots + field_gap;
                for (int channel = 0; channel < component_slots; ++channel) {
                    const int x = channel_pitch * channel;
                    theme::label(dc, body_, {x, y + field_height, x + 14, y + 2 * field_height},
                                 std::wstring_view(L"RGB" + channel, 1), theme::muted);
                }
            }
            y += stacked(metadata.kind) ? stacked_row_height : row_height;
        }
    }
}

LRESULT CALLBACK MaterialInspector::procedure(HWND window, UINT type, WPARAM wparam, LPARAM lparam) {
    if (type == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        auto *self = static_cast<MaterialInspector *>(create->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        SetPropW(window, platform::native_appearance_property, reinterpret_cast<HANDLE>(1));
    }
    const auto self = reinterpret_cast<MaterialInspector *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (type == WM_NCDESTROY) {
        RemovePropW(window, platform::native_appearance_property);
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        if (self) {
            self->window_ = nullptr;
        }
    } else if (self) {
        return self->message(type, wparam, lparam);
    }
    return DefWindowProcW(window, type, wparam, lparam);
}

LRESULT MaterialInspector::message(UINT type, WPARAM wparam, LPARAM lparam) {
    switch (type) {
        case WM_SIZE: arrange(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT region{};
            const auto dc = BeginPaint(window_, &region);
            paint(dc);
            EndPaint(window_, &region);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            const auto dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, type == WM_CTLCOLORSTATIC ? theme::muted : theme::text);
            SetBkColor(dc, theme::field);
            return reinterpret_cast<LRESULT>(edit_background_);
        }
        case WM_DRAWITEM: {
            const auto &item = *reinterpret_cast<const DRAWITEMSTRUCT *>(lparam);
            const auto slot = (item.CtlID - first_control) / component_slots;
            const auto &row = rows_[slot];
            theme::paint_button(item.hDC, body_, item.rcItem, row.values[0], {
                .selected = scene::material_properties[slot].kind == MaterialPropertyKind::Toggle && row.toggle,
                .pressed = (item.itemState & ODS_SELECTED) != 0,
                .focused = (item.itemState & ODS_FOCUS) != 0,
                .disabled = (item.itemState & ODS_DISABLED) != 0,
                .surface = theme::panel,
            });
            return TRUE;
        }
        case WM_COMMAND: {
            const auto id = static_cast<int>(LOWORD(wparam)) - first_control;
            if (id >= 0 && static_cast<unsigned>(id / component_slots) < rows_.size()) {
                const auto field = reinterpret_cast<HWND>(lparam);
                const auto property = static_cast<MaterialProperty>(id / component_slots);
                const auto channel = static_cast<unsigned>(id % component_slots);
                const auto &row = rows_[index(property)];
                if (HIWORD(wparam) == EN_SETFOCUS || HIWORD(wparam) == BN_SETFOCUS) {
                    reveal(field);
                }
                if (!refreshing_ && row.enabled) {
                    if (HIWORD(wparam) == EN_KILLFOCUS) {
                        auto value = field_text(field);
                        if (value != row.values[channel]) {
                            edit_(entity_, property, channel, std::move(value));
                        }
                    } else if (HIWORD(wparam) == BN_CLICKED) {
                        edit_(entity_, property, 0, {});
                    }
                }
            }
            return 0;
        }
        case WM_VSCROLL: {
            const int offset = scroll_positions_[static_cast<unsigned>(page_)];
            RECT area{};
            GetClientRect(window_, &area);
            switch (LOWORD(wparam)) {
                case SB_LINEUP: scroll(offset - row_height); break;
                case SB_LINEDOWN: scroll(offset + row_height); break;
                case SB_PAGEUP: scroll(offset - area.bottom); break;
                case SB_PAGEDOWN: scroll(offset + area.bottom); break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: {
                    SCROLLINFO info{sizeof(info), SIF_TRACKPOS};
                    if (GetScrollInfo(window_, SB_VERT, &info)) {
                        scroll(info.nTrackPos);
                    }
                    break;
                }
                case SB_TOP: scroll(0); break;
                case SB_BOTTOM: scroll(content_height_); break;
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            wheel_remaining_ += GET_WHEEL_DELTA_WPARAM(wparam);
            const int notches = wheel_remaining_ / WHEEL_DELTA;
            if (notches != 0) {
                wheel_remaining_ %= WHEEL_DELTA;
                unsigned lines = 3;
                SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
                RECT area{};
                GetClientRect(window_, &area);
                const int step = lines == WHEEL_PAGESCROLL ? area.bottom : row_height * static_cast<int>(lines);
                scroll(scroll_positions_[static_cast<unsigned>(page_)] - notches * step);
            }
            return 0;
        }
    }
    return DefWindowProcW(window_, type, wparam, lparam);
}

LRESULT CALLBACK MaterialInspector::edit_procedure(HWND edit, UINT type, WPARAM wparam, LPARAM lparam,
                                                   UINT_PTR id, DWORD_PTR context) {
    auto &self = *reinterpret_cast<MaterialInspector *>(context);
    if (type == WM_KEYDOWN && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
        if (wparam == VK_ESCAPE) {
            const auto slot = (id - first_control) / component_slots;
            const auto channel = (id - first_control) % component_slots;
            SetWindowTextW(edit, self.rows_[slot].values[channel].c_str());
        }
        SetFocus(self.focus_target_);
        return 0;
    }
    if (type == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
        return 0;
    }
    if (type == WM_NCDESTROY) {
        RemoveWindowSubclass(edit, edit_procedure, id);
    }
    return DefSubclassProc(edit, type, wparam, lparam);
}

} // namespace tajs::editor
