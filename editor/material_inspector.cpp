#include "editor/material_inspector.h"

#include "editor/property_widgets.h"
#include "engine/platform/window_appearance.h"
#include "engine/scene/units.h"

#include <commctrl.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <format>
#include <span>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
using scene::MaterialProperty;
using scene::MaterialPropertyKind;

constexpr wchar_t window_class[] = L"TajsEngineMaterialInspector";
constexpr int first_control = 700;
constexpr int component_slots = 3;
constexpr int first_swatch = 900;
constexpr int first_section = 950;
constexpr int first_slider = 1000;
constexpr int field_height = 23;
constexpr int section_height = field_height + theme::space_small;
constexpr int row_height = field_height + theme::space_small;
constexpr int field_gap = theme::space_small;
constexpr int rail_gap = theme::space;
constexpr int thumbnail_extent = 35;
constexpr int thumbnail_gap = thumbnail_extent + theme::space;
constexpr int texture_action_width = 28;
constexpr int texture_actions_width = 3 * texture_action_width + 2 * field_gap;

struct Section {
    const wchar_t *label;
    std::span<const MaterialProperty> properties;
    bool expanded = true;
};

using enum MaterialProperty;
constexpr std::array surface{
    BaseColor, Roughness, Metallic, NormalScale, OcclusionStrength, Opacity, AlphaCutoff, DoubleSided, Unlit, Emission
};
constexpr std::array optics{
    IndexOfRefraction, SpecularFactor, SpecularColor, Coat, CoatRoughness, CoatNormalScale, SheenColor, SheenRoughness,
    Transmission, Thickness, AttenuationColor, AttenuationDistance, DiffuseTransmission, DiffuseTransmissionColor, Dispersion
};
constexpr auto textures = [] {
    std::array<MaterialProperty, scene::material_texture_count> result{};
    for (unsigned i = 0; i < result.size(); ++i) {
        result[i] = static_cast<MaterialProperty>(static_cast<unsigned>(BaseColorTexture) + i);
    }
    return result;
}();
constexpr Section sections[]{
    {L"Surface", surface},
    {L"Optics", optics, false},
    {L"Textures", textures},
};
static_assert(surface.size() + optics.size() + textures.size() == scene::material_property_count);

constexpr auto index(MaterialProperty property) {
    return static_cast<unsigned>(property);
}

bool has_slider(MaterialProperty property) {
    return property == Roughness || property == Metallic || property == OcclusionStrength || property == SpecularFactor ||
           property == Coat || property == CoatRoughness || property == SheenRoughness ||
           property == Transmission || property == DiffuseTransmission;
}

constexpr bool stacked(MaterialPropertyKind kind) {
    return kind == MaterialPropertyKind::Color || kind == MaterialPropertyKind::Texture;
}

constexpr int property_height(MaterialPropertyKind kind) {
    if (kind == MaterialPropertyKind::Texture) {
        return thumbnail_extent + theme::space;
    }
    return row_height + (stacked(kind) ? field_height : 0);
}

std::wstring number_text(float value) {
    return std::format(L"{:.6g}", value);
}

std::wstring field_text(HWND field) {
    wchar_t value[32]{};
    GetWindowTextW(field, value, static_cast<int>(std::size(value)));
    return value;
}

void move_control(HWND control, int x, int y, int width, int height, bool visible) {
    if (visible) {
        SetWindowPos(control, nullptr, x, y, std::max(0, width), height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else if (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) {
        ShowWindow(control, SW_HIDE);
    }
}

TOOLINFOW tool(HWND parent, HWND control, const std::wstring &description) {
    TOOLINFOW info{TTTOOLINFOW_V2_SIZE};
    info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    info.hwnd = parent;
    info.uId = reinterpret_cast<UINT_PTR>(control);
    info.lpszText = const_cast<wchar_t *>(description.c_str());
    return info;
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
    tooltips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASS, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, window_, nullptr, instance, nullptr);
    if (tooltips_) {
        SendMessageW(tooltips_, TTM_SETMAXTIPWIDTH, 0, 460);
    }
    const auto add_control = [&](bool editable, const wchar_t *title, unsigned id) {
        const DWORD style = editable ? ES_AUTOHSCROLL | ES_RIGHT : BS_OWNERDRAW | BS_NOTIFY;
        const auto control = CreateWindowExW(0, editable ? L"EDIT" : L"BUTTON", title,
                                             WS_CHILD | WS_TABSTOP | style, 0, 0, 0, 0, window_,
                                             reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
        if (!control) {
            throw std::runtime_error("Could not create a material property control.");
        }
        SetWindowTheme(control, L"", L"");
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(body_), FALSE);
        if (!editable) {
            SetWindowSubclass(control, property_button_message, 1, 0);
        }
        return control;
    };
    constexpr const wchar_t *texture_actions[]{L"Choose", L"Clear", L"Reset"};
    // The header and its properties share the native tab order.
    for (unsigned i = 0; i < std::size(sections); ++i) {
        const auto &section = sections[i];
        auto caption = (section.expanded ? L"Collapse " : L"Expand ") + std::wstring(section.label);
        disclosures_.push_back({add_control(false, caption.c_str(), first_section + i), section.expanded});
        for (const auto property : section.properties) {
            const auto slot = index(property);
            const auto kind = scene::material_properties[slot].kind;
            auto &row = rows_[slot];
            const bool editable = kind == MaterialPropertyKind::Number || kind == MaterialPropertyKind::Color;
            if (kind == MaterialPropertyKind::Color) {
                auto name = L"Pick " + std::wstring(scene::material_properties[slot].label);
                row.swatch = add_control(false, name.c_str(), first_swatch + slot);
            }
            if (has_slider(property)) {
                row.slider = CreateWindowExW(0, TRACKBAR_CLASSW, scene::material_property_metadata(property).label,
                                            WS_CHILD | WS_TABSTOP | TBS_NOTICKS, 0, 0, 0, 0, window_,
                                            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(first_slider + slot)), instance, nullptr);
                if (row.slider) {
                    SendMessageW(row.slider, TBM_SETRANGE, FALSE, MAKELPARAM(0, 100));
                    SendMessageW(row.slider, TBM_SETPAGESIZE, 0, 10);
                    SetWindowSubclass(row.slider, slider_procedure, 1, reinterpret_cast<DWORD_PTR>(this));
                }
            }
            const bool texture = kind == MaterialPropertyKind::Texture;
            const unsigned count = kind == MaterialPropertyKind::Color || texture ? component_slots : 1;
            for (unsigned channel = 0; channel < count; ++channel) {
                const auto id = first_control + slot * component_slots + channel;
                const auto control = add_control(editable, texture ? texture_actions[channel] : L"", id);
                row.controls[channel] = control;
                if (editable) {
                    SendMessageW(control, EM_SETLIMITTEXT, 24, 0);
                    SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(5, 6));
                    SetWindowSubclass(control, edit_procedure, id, reinterpret_cast<DWORD_PTR>(this));
                }
            }
            if (texture && tooltips_) {
                row.texture_tooltip = L"Choose a PNG or JPEG image.";
                auto info = tool(window_, row.controls[0], row.texture_tooltip);
                SendMessageW(tooltips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
            }
        }
    }
    theme::style_scrollbars(window_);
}

void MaterialInspector::close() {
    if (tooltips_) {
        DestroyWindow(tooltips_);
        tooltips_ = nullptr;
    }
    if (window_) {
        refreshing_ = true;
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (edit_background_) {
        DeleteObject(edit_background_);
        edit_background_ = nullptr;
    }
    disclosures_.clear();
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
        if (metadata.kind == MaterialPropertyKind::Texture) {
            const auto asset = row.enabled ? scene::material_texture(*object, property).image : nullptr;
            if (row.image != asset) {
                row.image = asset;
                row.preview = {};
                row.preview_attempted = false;
            }
            const auto source = row.enabled ? scene::material_texture_source(*object, property) : std::filesystem::path{};
            row.texture_detail = !row.enabled ? L"No compatible UVs" :
                                 !source.empty() ? source.filename().wstring() :
                                 row.image ? L"Inherited from glTF" :
                                 row.overridden ? L"Cleared override" : L"No image";
            auto description = source.empty() ? row.texture_detail : source.wstring();
            if (row.image) {
                description += L"\nUV " + std::to_wstring(scene::material_texture(*object, property).texcoord);
            }
            if (tooltips_ && row.texture_tooltip != description) {
                row.texture_tooltip = description;
                auto info = tool(window_, row.controls[0], row.texture_tooltip);
                SendMessageW(tooltips_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&info));
            }
            EnableWindow(row.controls[0], row.enabled);
            EnableWindow(row.controls[1], row.enabled && row.image != nullptr);
            EnableWindow(row.controls[2], row.overridden);
            continue;
        }
        std::array<std::wstring, 3> values;
        if (row.enabled) {
            const auto value = scene::material_property_value(*object, property);
            if (const auto number = std::get_if<float>(&value)) {
                values[0] = metadata.unit == scene::MaterialPropertyUnit::Meters
                          ? scene::format_distance_meters(*number, always_meters) : number_text(*number);
                if (row.slider && GetCapture() != row.slider) {
                    SendMessageW(row.slider, TBM_SETPOS, TRUE, std::lround(*number * 100));
                }
            } else if (const auto color = std::get_if<DirectX::XMFLOAT3>(&value)) {
                values = {number_text(color->x), number_text(color->y), number_text(color->z)};
                row.color = color_swatch(*color);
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
            } else if (control != GetFocus() && metadata.kind != MaterialPropertyKind::Toggle &&
                       field_text(control) != values[channel]) {
                // Reformat an accepted edit, or restore a rejected one, after the editor publishes its result.
                SetWindowTextW(control, values[channel].c_str());
            }
            EnableWindow(control, row.enabled);
        }
        if (row.swatch) {
            EnableWindow(row.swatch, row.enabled);
        }
        if (row.slider) {
            EnableWindow(row.slider, row.enabled);
        }
        row.values = std::move(values);
    }
    refreshing_ = false;
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void MaterialInspector::arrange() {
    if (arranging_ || disclosures_.size() != std::size(sections)) {
        return;
    }
    arranging_ = true;
    content_height_ = 0;
    for (unsigned i = 0; i < disclosures_.size(); ++i) {
        content_height_ += section_height;
        if (disclosures_[i].expanded) {
            for (const auto property : sections[i].properties) {
                content_height_ += property_height(scene::material_property_metadata(property).kind);
            }
        }
    }
    RECT area{};
    GetClientRect(window_, &area);
    const int page_height = std::max(1, static_cast<int>(area.bottom));
    auto &offset = scroll_position_;
    offset = std::clamp(offset, 0, std::max(0, content_height_ - page_height));
    SCROLLINFO range{sizeof(range), SIF_RANGE | SIF_PAGE | SIF_POS, 0, content_height_ - 1,
                     static_cast<UINT>(page_height), offset, 0};
    SetScrollInfo(window_, SB_VERT, &range, TRUE);
    GetClientRect(window_, &area);
    const int end = std::max(1, static_cast<int>(area.right) - rail_gap);
    const int value_width = std::min(108, end / 3);
    int y = -offset;
    for (unsigned section_index = 0; section_index < disclosures_.size(); ++section_index) {
        const auto &section = sections[section_index];
        const auto &disclosure = disclosures_[section_index];
        move_control(disclosure.control, 0, y, end, field_height, true);
        y += section_height;
        for (const auto property : section.properties) {
            const auto slot = index(property);
            auto &row = rows_[slot];
            const auto kind = scene::material_properties[slot].kind;
            row.visible = disclosure.expanded;
            const bool texture = kind == MaterialPropertyKind::Texture;
            const bool color = kind == MaterialPropertyKind::Color;
            const bool slider_visible = row.slider && end >= 238;
            const int slider_left = end / 2;
            const int field_width = slider_visible ? 54 : value_width;
            if (row.visible) {
                const int label_end = texture ? end - texture_actions_width - field_gap :
                                      color ? end - 46 : slider_visible ? slider_left - field_gap : end - value_width - field_gap;
                row.label = {texture ? thumbnail_gap : 0, y, label_end, y + (texture ? 17 : field_height)};
            }
            if (row.swatch) {
                move_control(row.swatch, end - 42, y, 42, field_height, row.visible);
            }
            if (row.slider) {
                move_control(row.slider, slider_left, y, end - slider_left - field_width - field_gap,
                             field_height, row.visible && slider_visible);
            }
            const int channel_width = (end - 2 * field_gap) / component_slots;
            for (unsigned channel = 0; channel < row.controls.size(); ++channel) {
                const auto control = row.controls[channel];
                if (!control) {
                    break;
                }
                if (texture) {
                    const int x = end - texture_actions_width + (texture_action_width + field_gap) * static_cast<int>(channel);
                    move_control(control, x, y + 5, texture_action_width, field_height, row.visible);
                } else if (color) {
                    const int x = (channel_width + field_gap) * static_cast<int>(channel) + 14;
                    move_control(control, x, y + field_height, channel_width - 14, field_height, row.visible);
                } else {
                    move_control(control, end - field_width, y, field_width, field_height, row.visible);
                }
            }
            if (row.visible) {
                y += property_height(kind);
            }
        }
    }
    arranging_ = false;
    InvalidateRect(window_, nullptr, FALSE);
}

void MaterialInspector::scroll(int offset) {
    RECT area{};
    GetClientRect(window_, &area);
    auto &position = scroll_position_;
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
    const int position = scroll_position_;
    const int id = GetDlgCtrlID(field);
    const auto &rows = rows_;
    const int top = id >= first_section ? bounds.top :
                    id >= first_swatch ? rows[id - first_swatch].label.top :
                    rows[(id - first_control) / component_slots].label.top;
    if (top < 0) {
        scroll(position + top);
    } else if (bounds.bottom > area.bottom) {
        scroll(position + bounds.bottom - area.bottom);
    }
}

void MaterialInspector::paint_texture(HDC dc, Row &row, const RECT &area) {
    const int top = area.top;
    const RECT thumbnail{0, top, thumbnail_extent, top + thumbnail_extent};
    theme::rounded(dc, thumbnail, theme::field);
    if (row.image && !row.preview_attempted) {
        row.preview_attempted = true;
        try {
            row.preview = platform::decode_texture_image(row.image->encoded, thumbnail_extent - 4);
            auto &pixels = row.preview.pixels;
            for (unsigned y = 0; y < row.preview.height; ++y) {
                for (unsigned x = 0; x < row.preview.width; ++x) {
                    auto *texel = pixels.data() + (y * row.preview.width + x) * 4;
                    const unsigned checker = (x / 6 + y / 6) % 2 ? 94 : 55;
                    const unsigned alpha = texel[3];
                    std::swap(texel[0], texel[2]);
                    for (auto channel : {0, 1, 2}) {
                        texel[channel] = static_cast<std::uint8_t>((texel[channel] * alpha + checker * (255 - alpha)) / 255);
                    }
                }
            }
        } catch (const std::exception &) {
            // Binding controls remain usable even when a preview cannot be decoded.
        }
    }
    if (!row.preview.pixels.empty()) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = static_cast<LONG>(row.preview.width);
        info.bmiHeader.biHeight = -static_cast<LONG>(row.preview.height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        const int width = static_cast<int>(row.preview.width);
        const int height = static_cast<int>(row.preview.height);
        StretchDIBits(dc, (thumbnail_extent - width) / 2, top + (thumbnail_extent - height) / 2, width, height,
                      0, 0, width, height, row.preview.pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
    } else {
        theme::label(dc, heading_, thumbnail, row.image ? L"?" : L"\u2014", theme::muted, DT_CENTER);
    }
    theme::label(dc, body_, {thumbnail_gap, area.bottom, area.right, top + thumbnail_extent},
                 row.texture_detail, row.overridden ? theme::text : theme::muted);
}

void MaterialInspector::paint(HDC dc) {
    RECT area{};
    GetClientRect(window_, &area);
    theme::fill(dc, area, theme::panel);
    const int end = std::max(1, static_cast<int>(area.right) - rail_gap);
    for (unsigned slot = 0; slot < rows_.size(); ++slot) {
        auto &row = rows_[slot];
        const auto &metadata = scene::material_properties[slot];
        if (!row.visible || row.label.top >= area.bottom ||
            row.label.top + property_height(metadata.kind) <= area.top) {
            continue;
        }
        const auto caption = metadata.unit == scene::MaterialPropertyUnit::Luminance
                           ? std::wstring(metadata.label) + L" (cd/m\u00B2)" : std::wstring(metadata.label);
        theme::label(dc, body_, row.label, caption, row.overridden ? theme::accent : theme::text);
        if (metadata.kind == MaterialPropertyKind::Color) {
            if (slot == index(BaseColor) && end >= 190) {
                const auto hex = std::format(L"#{:02X}{:02X}{:02X}", GetRValue(row.color), GetGValue(row.color),
                                             GetBValue(row.color));
                theme::label(dc, body_, {end - 116, row.label.top, end - 48, row.label.bottom}, hex, theme::muted, DT_RIGHT);
            }
            const int channel_pitch = (end - 2 * field_gap) / component_slots + field_gap;
            for (int channel = 0; channel < component_slots; ++channel) {
                const int x = channel_pitch * channel;
                theme::label(dc, body_, {x, row.label.bottom, x + 14, row.label.bottom + field_height},
                             std::wstring_view(L"RGB" + channel, 1), theme::muted);
            }
        } else if (metadata.kind == MaterialPropertyKind::Texture) {
            paint_texture(dc, row, row.label);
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
            if (item.CtlID >= first_section) {
                const auto section = item.CtlID - first_section;
                paint_disclosure(item, heading_, sections[section].label, disclosures_[section].expanded);
                return TRUE;
            }
            if (item.CtlID >= first_swatch) {
                paint_swatch(item, body_, rows_[item.CtlID - first_swatch].color);
                return TRUE;
            }
            const auto slot = (item.CtlID - first_control) / component_slots;
            const auto &row = rows_[slot];
            auto style = theme::button_style(item);
            style.selected = scene::material_properties[slot].kind == MaterialPropertyKind::Toggle && row.toggle;
            constexpr std::array texture_icons{L"\u2026", L"\u00d7", L"\u21ba"};
            const auto caption = scene::material_properties[slot].kind == MaterialPropertyKind::Texture
                               ? std::wstring_view(texture_icons[(item.CtlID - first_control) % component_slots])
                               : std::wstring_view(row.values[0]);
            theme::paint_button(item.hDC, body_, item.rcItem, caption, style);
            return TRUE;
        }
        case WM_COMMAND: {
            const auto control = reinterpret_cast<HWND>(lparam);
            const auto notification = HIWORD(wparam);
            if (LOWORD(wparam) >= first_section) {
                const auto section = LOWORD(wparam) - first_section;
                auto &disclosure = disclosures_[section];
                if (notification == BN_CLICKED) {
                    disclosure.expanded = !disclosure.expanded;
                    const auto name = (disclosure.expanded ? L"Collapse " : L"Expand ") +
                                      std::wstring(sections[section].label);
                    SetWindowTextW(control, name.c_str());
                    arrange();
                    reveal(control);
                } else if (notification == BN_SETFOCUS) {
                    reveal(control);
                }
                return 0;
            }
            if (LOWORD(wparam) >= first_swatch) {
                const auto slot = LOWORD(wparam) - first_swatch;
                if (notification == BN_CLICKED && !refreshing_ && rows_[slot].enabled) {
                    edit_(entity_, static_cast<MaterialProperty>(slot),
                          static_cast<unsigned>(MaterialWidgetCommand::PickColor), {});
                } else if (notification == BN_SETFOCUS) {
                    reveal(control);
                }
                return 0;
            }
            const auto id = static_cast<int>(LOWORD(wparam)) - first_control;
            if (id >= 0 && static_cast<unsigned>(id / component_slots) < rows_.size()) {
                const auto property = static_cast<MaterialProperty>(id / component_slots);
                const auto channel = static_cast<unsigned>(id % component_slots);
                const auto &row = rows_[index(property)];
                if (notification == EN_SETFOCUS || notification == BN_SETFOCUS) {
                    reveal(control);
                }
                if (!refreshing_ && row.enabled) {
                    if (notification == EN_KILLFOCUS) {
                        auto value = field_text(control);
                        if (value != row.values[channel]) {
                            edit_(entity_, property, channel, std::move(value));
                        }
                    } else if (notification == BN_CLICKED && IsWindowEnabled(control)) {
                        const unsigned action = scene::material_property_metadata(property).kind == MaterialPropertyKind::Texture
                            ? static_cast<unsigned>(MaterialWidgetCommand::ChooseTexture) + channel : 0;
                        edit_(entity_, property, action, {});
                    }
                }
            }
            return 0;
        }
        case WM_VSCROLL: {
            const int offset = scroll_position_;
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
        case WM_HSCROLL: {
            const auto slider = reinterpret_cast<HWND>(lparam);
            const auto slot = slider ? GetDlgCtrlID(slider) - first_slider : -1;
            if (slot >= 0 && static_cast<unsigned>(slot) < rows_.size() && rows_[slot].slider == slider) {
                InvalidateRect(slider, nullptr, FALSE);
                if (!refreshing_ && rows_[slot].enabled && LOWORD(wparam) == TB_ENDTRACK) {
                    const auto position = SendMessageW(slider, TBM_GETPOS, 0, 0);
                    edit_(entity_, static_cast<MaterialProperty>(slot), 0, number_text(static_cast<float>(position) / 100));
                }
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
                scroll(scroll_position_ - notches * step);
            }
            return 0;
        }
    }
    return DefWindowProcW(window_, type, wparam, lparam);
}

LRESULT CALLBACK MaterialInspector::slider_procedure(HWND slider, UINT message, WPARAM wparam, LPARAM lparam,
                                                      UINT_PTR id, DWORD_PTR context) {
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(slider, &paint);
        RECT area{}, thumb{};
        GetClientRect(slider, &area);
        SendMessageW(slider, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
        theme::fill(dc, area, theme::panel);
        const int y = (area.bottom + area.top) / 2;
        const int left = area.left + 7;
        const int right = area.right - 7;
        const int position = std::clamp(static_cast<int>((thumb.left + thumb.right) / 2), left, std::max(left, right));
        const auto foreground = IsWindowEnabled(slider) ? theme::accent : theme::muted;
        theme::rounded(dc, {left, y - 2, right, y + 2}, theme::field, 4);
        theme::rounded(dc, {left, y - 2, position, y + 2}, foreground, 4);
        theme::rounded(dc, {position - 5, y - 5, position + 5, y + 5}, foreground, 10);
        theme::rounded(dc, {position - 3, y - 3, position + 3, y + 3}, theme::text, 6);
        if (GetFocus() == slider) {
            theme::fill(dc, {left, area.bottom - 2, right, area.bottom - 1}, foreground);
        }
        EndPaint(slider, &paint);
        return 0;
    }
    if (message == WM_ERASEBKGND) {
        return 1;
    }
    if (message == WM_SETFOCUS) {
        reinterpret_cast<MaterialInspector *>(context)->reveal(slider);
    } else if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(slider, slider_procedure, id);
    }
    return DefSubclassProc(slider, message, wparam, lparam);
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
