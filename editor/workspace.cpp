#include "editor/workspace.h"

#include "editor/scene_tools.h"
#include "engine/scene/units.h"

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
constexpr int right = 306;
constexpr int side_content_width = right - 30;
constexpr int axis_width = (side_content_width - 12) / 3;
constexpr int axis_pitch = axis_width + 6;
constexpr int setting_value_width = 102;
constexpr unsigned outliner_id = 450;
constexpr unsigned output_id = 451;
constexpr unsigned technique_id = 452;
constexpr unsigned exposure_id = 453;
constexpr unsigned settings_category_id = 454;
constexpr unsigned indirect_effects_id = 457;
constexpr unsigned indirect_probes_id = 458;
constexpr unsigned asset_list_id = 459;
constexpr unsigned render_field_base = 470;
constexpr unsigned field_base = 500;
constexpr UINT_PTR exposure_subclass = 100;
constexpr UINT_PTR render_subclass_base = 200;

constexpr int exposure_y = top + 203;
constexpr int shadow_technique_y = top + 228;
constexpr int ao_toggle_y = top + 191;
constexpr int ray_ao_toggle_y = top + 227;
constexpr int reflection_toggle_y = top + 349;
constexpr int hybrid_reflection_y = top + 389;
constexpr int temporal_antialiasing_y = top + 248;

struct RenderSetting {
    const wchar_t *label;
    float FrameOptions::*value;
    int y;
    bool distance = false;
};

constexpr std::array render_settings{
    RenderSetting{L"Radius", &FrameOptions::ao_radius, top + 264, true},
    RenderSetting{L"Strength", &FrameOptions::ao_intensity, top + 300},
    RenderSetting{L"Maximum distance", &FrameOptions::reflection_range, top + 430, true},
    RenderSetting{L"Strength", &FrameOptions::reflection_strength, top + 468},
    RenderSetting{L"Filter scale", &FrameOptions::shadow_filter_scale, top + 270},
    RenderSetting{L"Scale (cd/m\u00B2)", nullptr, top + 430},
    RenderSetting{L"Yaw (\u00B0)", nullptr, top + 468},
    RenderSetting{L"Sample limit", nullptr, top + 173},
    RenderSetting{L"Maximum bounces", nullptr, top + 212},
    RenderSetting{L"Near clip", nullptr, top + 173, true},
    RenderSetting{L"Far clip", nullptr, top + 212, true},
    RenderSetting{L"Probe spacing", &FrameOptions::probe_spacing, top + 230, true},
    RenderSetting{L"Trace radius", &FrameOptions::probe_radius, top + 268, true},
    RenderSetting{L"Strength", &FrameOptions::probe_strength, top + 306},
};
static_assert(render_settings.size() == static_cast<unsigned>(RenderParameter::Count));

constexpr std::array category_labels{L"Lighting", L"Indirect lighting", L"Display", L"Geometry", L"Reference", L"Camera"};
constexpr std::array shape_labels{L"Box", L"Column", L"Mesh", L"Point light", L"Spotlight", L"Group"};
constexpr std::array shape_glyphs{L"\u25A1", L"\u25CB", L"\u25C7", L"\u2609", L"\u25B3", L"\u229E"};
constexpr std::array light_color_fields{Field::LightRed, Field::LightGreen, Field::LightBlue};
constexpr std::array light_direction_fields{Field::LightDirectionX, Field::LightDirectionY, Field::LightDirectionZ};

int light_color_top(int selection) {
    return top + (selection == light_selection ? 163 : 213);
}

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
        button(Action::Open, L"File");
        button(Action::Save, L"Save");
        button(Action::SaveAs, L"Save as");
        button(Action::Undo, L"Undo");
        button(Action::Redo, L"Redo");
        button(Action::SelectTool, L"Select");
        button(Action::MoveTool, L"Move");
        button(Action::Capture, L"Save PNG");
        button(Action::Inspector, L"Inspector");
        button(Action::Settings, L"Scene settings");
        button(Action::EditorSettings, L"Editor settings");
        button(Action::ProjectScenes, L"Project scenes");
        button(Action::ShowOutliner, L"Outliner");
        button(Action::ShowAssets, L"Assets");
        button(Action::ImportAsset, L"Import...");
        button(Action::PlaceAsset, L"Add to scene");
        button(Action::ReimportAsset, L"Reimport");
        button(Action::AddBox, L"+ Box");
        button(Action::AddColumn, L"+ Column");
        button(Action::AddPointLight, L"Point light");
        button(Action::AddSpotLight, L"Spotlight");
        button(Action::AddGroup, L"+ Group");
        button(Action::ChooseParent, L"Parent...");
        button(Action::DeleteObject, L"Delete object");
        button(Action::OpenColor, L"Base color");
        button(Action::ToggleLightShadows, L"Cast shadows");
        button(Action::UseCamera, L"Set scene camera");
        output_choice_ = combo(output_id);
        for (const auto output : viewport_outputs) {
            SendMessageW(output_choice_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(outputs[static_cast<unsigned>(output)].name));
        }
        indirect_effects_ = control(L"BUTTON", L"AO / Reflections", indirect_effects_id, BS_OWNERDRAW | WS_TABSTOP);
        indirect_probes_ = control(L"BUTTON", L"Diffuse probes", indirect_probes_id, BS_OWNERDRAW | WS_TABSTOP);
        settings_category_ = combo(settings_category_id);
        for (const auto *category : category_labels) {
            SendMessageW(settings_category_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(category));
        }
        SendMessageW(settings_category_, CB_SETCURSEL, static_cast<unsigned>(category_), 0);
        technique_choice_ = combo(technique_id);
        for (const auto &technique : techniques) {
            SendMessageW(technique_choice_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(technique.label));
        }
        const auto add_render_field = [&](RenderParameter parameter) {
            const auto index = static_cast<unsigned>(parameter);
            render_fields_[index] = number_field(render_field_base + index, render_subclass_base + index);
        };
        add_render_field(RenderParameter::ShadowFilterScale);
        button(Action::ToggleOcclusion, L"Ambient occlusion");
        button(Action::ToggleRayOcclusion, L"Ray-traced AO");
        add_render_field(RenderParameter::AoRadius);
        add_render_field(RenderParameter::AoIntensity);
        button(Action::ToggleReflections, L"Screen-space reflections");
        button(Action::ToggleHybridReflections, L"Ray-traced fallback");
        add_render_field(RenderParameter::ReflectionRange);
        add_render_field(RenderParameter::ReflectionStrength);
        add_render_field(RenderParameter::EnvironmentStrength);
        add_render_field(RenderParameter::EnvironmentYaw);
        add_render_field(RenderParameter::ReferenceSamples);
        add_render_field(RenderParameter::ReferenceBounces);
        add_render_field(RenderParameter::CameraNear);
        add_render_field(RenderParameter::CameraFar);
        add_render_field(RenderParameter::ProbeSpacing);
        add_render_field(RenderParameter::ProbeRadius);
        add_render_field(RenderParameter::ProbeStrength);
        button(Action::ToggleDiffuseProbes, L"Diffuse probes");
        button(Action::ChooseEnvironment, L"Choose HDR...");
        button(Action::ClearEnvironment, L"Clear");
        exposure_field_ = number_field(exposure_id, exposure_subclass);
        button(Action::ToggleTemporalAntialiasing, L"Temporal antialiasing");
        button(Action::ToggleGpuCulling, L"GPU frustum culling");
        button(Action::ResetSettings, L"Restore scene defaults");

        outliner_ = control(L"LISTBOX", L"", outliner_id, LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
                           LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
        SendMessageW(outliner_, LB_SETITEMHEIGHT, 0, 28);
        asset_list_ = control(L"LISTBOX", L"", asset_list_id, LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
                             LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
        SendMessageW(asset_list_, LB_SETITEMHEIGHT, 0, 28);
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
            {FVIRTKEY | FCONTROL, VK_OEM_COMMA, static_cast<WORD>(number(Action::EditorSettings))},
            {FVIRTKEY, VK_F12, static_cast<WORD>(number(Action::Capture))}
        };
        window_.set_shortcuts(shortcuts);
        sync_panels();
        sync_asset_browser();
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
    for (unsigned index = 0; index < render_fields_.size(); ++index) {
        RemoveWindowSubclass(render_fields_[index], edit_message, render_subclass_base + index);
    }
    RemoveWindowSubclass(exposure_field_, edit_message, exposure_subclass);
    DeleteDC(paint_dc_);
    DeleteObject(paint_bitmap_);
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

HWND Workspace::number_field(unsigned id, UINT_PTR subclass) {
    const auto field = control(L"EDIT", L"", id, ES_AUTOHSCROLL | ES_RIGHT | WS_TABSTOP);
    SendMessageW(field, EM_SETLIMITTEXT, 24, 0);
    SendMessageW(field, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
    SetWindowSubclass(field, edit_message, subclass, reinterpret_cast<DWORD_PTR>(this));
    return field;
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
    top_button(Action::ProjectScenes, 490, 116);
    top_button(Action::EditorSettings, client.right - 141, 127);
    const int tools_x = std::max(614, static_cast<int>(client.right / 2) - 68);
    top_button(Action::SelectTool, tools_x, 63);
    top_button(Action::MoveTool, tools_x + 68, 63);
    place(button_handle(Action::ShowOutliner), 14, top + 7, 93, 28);
    place(button_handle(Action::ShowAssets), 113, top + 7, 89, 28);
    place(button_handle(Action::ImportAsset), 14, top + 43, 83, 29);
    place(button_handle(Action::PlaceAsset), 103, top + 43, 99, 29);
    place(button_handle(Action::ReimportAsset), 14, top + 77, 188, 29);
    place(button_handle(Action::AddBox), 14, top + 43, 83, 29);
    place(button_handle(Action::AddColumn), 103, top + 43, 99, 29);
    place(button_handle(Action::AddPointLight), 14, top + 77, 98, 29);
    place(button_handle(Action::AddSpotLight), 111, top + 77, 91, 29);
    const int hierarchy_row = top + 110;
    place(button_handle(Action::AddGroup), 14, hierarchy_row, 91, 29);
    place(button_handle(Action::ChooseParent), 111, hierarchy_row, 91, 29);
    place(outliner_, 8, top + 144, left - 16, client.bottom - status_height - top - 180);
    place(asset_list_, 8, top + 115, left - 16, client.bottom - status_height - top - 124);
    place(button_handle(Action::DeleteObject), 14, client.bottom - status_height - 34, left - 28, 26);

    const int side = center_.right + 15;
    place(button_handle(Action::Inspector), side, top + 7, 102, 28);
    place(button_handle(Action::Settings), side + 108, top + 7, side_content_width - 108, 28);
    place(fields_[0], side, top + 92, side_content_width, 29);
    for (int axis = 0; axis < 3; ++axis) {
        place(fields_[1 + axis], side + axis * axis_pitch, top + (selection_ == light_selection ? 126 : 176), axis_width, 29);
        place(fields_[4 + axis], side + axis * axis_pitch, top + 256, axis_width, 29);
    }
    place(button_handle(Action::OpenColor), side, top + 321, right - 30, 32);
    place(fields_[static_cast<unsigned>(Field::Roughness)], side, top + 381, 122, 29);
    place(fields_[static_cast<unsigned>(Field::Metallic)], side + 130, top + 381, 122, 29);
    const auto color_start = light_color_top(selection_);
    for (int axis = 0; axis < 3; ++axis) {
        place(fields_[static_cast<unsigned>(light_color_fields[axis])], side + axis * axis_pitch, color_start + 39, axis_width, 29);
        place(fields_[static_cast<unsigned>(light_direction_fields[axis])], side + axis * axis_pitch, top + 381, axis_width, 29);
    }
    place(fields_[static_cast<unsigned>(Field::LightIntensity)], side, color_start + 93, 122, 29);
    place(fields_[static_cast<unsigned>(Field::LightRange)], side + 130, color_start + 93, 122, 29);
    place(fields_[static_cast<unsigned>(Field::SpotInner)], side, top + 434, 122, 29);
    place(fields_[static_cast<unsigned>(Field::SpotOuter)], side + 130, top + 434, 122, 29);
    const bool spotlight = selection_ >= 0 && object_shapes_[selection_] == scene::Shape::SpotLight;
    place(button_handle(Action::ToggleLightShadows), side, top + (spotlight ? 470 : 345), right - 30, 30);
    place(button_handle(Action::UseCamera), side, client.bottom - status_height - 45, right - 30, 30);

    const int pass_y = center_.bottom + 6;
    place(output_choice_, left + 80, pass_y, 196, 240);
    place(button_handle(Action::Capture), center_.right - 108, pass_y, 93, 30);
    place(settings_category_, side, top + 116, side_content_width, 202);
    const int tab_width = (side_content_width - 8) / 2;
    place(indirect_effects_, side, top + 153, tab_width, 28);
    place(indirect_probes_, side + tab_width + 8, top + 153, tab_width, 28);
    place(button_handle(Action::ToggleDiffuseProbes), side, top + 191, right - 30, 32);
    place(technique_choice_, side, shadow_technique_y, right - 30, 160);
    place(button_handle(Action::ToggleOcclusion), side, ao_toggle_y, right - 30, 32);
    place(button_handle(Action::ToggleRayOcclusion), side, ray_ao_toggle_y, right - 30, 32);
    place(button_handle(Action::ToggleReflections), side, reflection_toggle_y, right - 30, 32);
    place(button_handle(Action::ToggleHybridReflections), side, hybrid_reflection_y, right - 30, 32);
    for (unsigned index = 0; index < render_fields_.size(); ++index) {
        place(render_fields_[index], side + side_content_width - setting_value_width, render_settings[index].y,
              setting_value_width, 29);
    }
    place(exposure_field_, side + side_content_width - setting_value_width, exposure_y, setting_value_width, 29);
    place(button_handle(Action::ToggleTemporalAntialiasing), side, temporal_antialiasing_y, right - 30, 32);
    place(button_handle(Action::ChooseEnvironment), side, top + 391, 164, 30);
    place(button_handle(Action::ClearEnvironment), side + 172, top + 391, 80, 30);
    place(button_handle(Action::ToggleGpuCulling), side, top + 169, right - 30, 32);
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
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            const auto context = reinterpret_cast<HDC>(wparam);
            const bool list = type == WM_CTLCOLORLISTBOX;
            SetTextColor(context, type == WM_CTLCOLORSTATIC ? muted : text);
            SetBkColor(context, list ? panel : control_fill);
            return reinterpret_cast<LRESULT>(list ? panel_background_ : field_background_);
        }
        case WM_DRAWITEM:
            paint_control(*reinterpret_cast<const DRAWITEMSTRUCT *>(lparam));
            return TRUE;
        case WM_COMMAND: {
            const unsigned command = LOWORD(wparam);
            const unsigned notice = HIWORD(wparam);
            if (command == outliner_id && notice == LBN_SELCHANGE) {
                const auto row = static_cast<int>(SendMessageW(outliner_, LB_GETCURSEL, 0, 0));
                if (row == 0) {
                    events_.push_back({Action::SelectObject, light_selection});
                } else if (row > 0 && static_cast<std::size_t>(row - 1) < hierarchy_.size()) {
                    events_.push_back({Action::SelectObject, static_cast<int>(hierarchy_[row - 1].object)});
                }
            } else if (command == asset_list_id && (notice == LBN_SELCHANGE || notice == LBN_DBLCLK)) {
                sync_asset_browser();
                if (notice == LBN_DBLCLK && selected_asset() != 0 && !assets_busy_) {
                    events_.push_back({Action::PlaceAsset});
                }
            } else if ((command == indirect_effects_id || command == indirect_probes_id) && notice == BN_CLICKED) {
                probe_settings_ = command == indirect_probes_id;
                sync_panels();
                InvalidateRect(indirect_effects_, nullptr, FALSE);
                InvalidateRect(indirect_probes_, nullptr, FALSE);
                InvalidateRect(window_.handle(), nullptr, FALSE);
            } else if (command == settings_category_id && notice == CBN_SELCHANGE) {
                const LRESULT row = SendMessageW(settings_category_, CB_GETCURSEL, 0, 0);
                if (row >= 0 && static_cast<std::size_t>(row) < category_labels.size()) {
                    category_ = static_cast<SettingsCategory>(row);
                    sync_panels();
                    InvalidateRect(window_.handle(), nullptr, FALSE);
                }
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
            } else if (command >= render_field_base && command < render_field_base + render_fields_.size()) {
                if (notice == EN_KILLFOCUS) {
                    const auto index = command - render_field_base;
                    wchar_t value[32]{};
                    GetWindowTextW(render_fields_[index], value, static_cast<int>(std::size(value)));
                    if (value != render_parameter_text(index)) {
                        events_.push_back({Action::CommitRenderParameter, static_cast<int>(index), value});
                    }
                }
            } else if (command >= field_base && command < field_base + fields_.size()) {
                if (notice == EN_KILLFOCUS) {
                    const auto field = reinterpret_cast<HWND>(lparam);
                    wchar_t value[128]{};
                    GetWindowTextW(field, value, static_cast<int>(std::size(value)));
                    events_.push_back({Action::CommitField, static_cast<int>(command - field_base), value});
                }
            } else if (notice <= 1) {
                const HWND focused = GetFocus();
                if (notice == 1 && (focused == exposure_field_ ||
                                    std::ranges::find(fields_, focused) != fields_.end() ||
                                    std::ranges::find(render_fields_, focused) != render_fields_.end())) {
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
    const HDC destination = BeginPaint(window_.handle(), &paint_info);
    RECT client{};
    GetClientRect(window_.handle(), &client);
    const auto &damage = paint_info.rcPaint;
    if (!IsRectEmpty(&damage)) {
        const auto dc = paint_buffer(destination, client);
        const int saved = dc ? SaveDC(dc) : 0;
        if (saved) {
            // Keep intermediate background fills off-screen while the chrome is redrawn.
            IntersectClipRect(dc, damage.left, damage.top, damage.right, damage.bottom);
            paint_content(dc, client);
            RestoreDC(dc, saved);
            BitBlt(destination, damage.left, damage.top, damage.right - damage.left, damage.bottom - damage.top,
                   dc, damage.left, damage.top, SRCCOPY);
        } else {
            paint_content(destination, client);
        }
    }
    EndPaint(window_.handle(), &paint_info);
}

HDC Workspace::paint_buffer(HDC destination, const RECT &client) {
    const SIZE size{client.right - client.left, client.bottom - client.top};
    if (size.cx <= 0 || size.cy <= 0) {
        return nullptr;
    }
    if (!paint_dc_) {
        paint_dc_ = CreateCompatibleDC(destination);
    }
    if (!paint_dc_ || (paint_bitmap_ && paint_size_.cx == size.cx && paint_size_.cy == size.cy)) {
        return paint_dc_;
    }
    const HBITMAP bitmap = CreateCompatibleBitmap(destination, size.cx, size.cy);
    if (!bitmap) {
        return nullptr;
    }
    const auto previous = SelectObject(paint_dc_, bitmap);
    if (!previous || previous == HGDI_ERROR) {
        DeleteObject(bitmap);
        return nullptr;
    }
    DeleteObject(paint_bitmap_);
    paint_bitmap_ = bitmap;
    paint_size_ = size;
    return paint_dc_;
}

void Workspace::paint_content(HDC dc, const RECT &client) const {
    fill(dc, client, frame_color);
    fill(dc, {0, top, left, client.bottom - status_height}, panel);
    fill(dc, {center_.right, top, client.right, client.bottom - status_height}, panel);
    fill(dc, {0, top - 1, client.right, top}, line);
    fill(dc, {left - 1, top, left, client.bottom - status_height}, line);
    fill(dc, {center_.right, top, center_.right + 1, client.bottom - status_height}, line);
    fill(dc, {0, client.bottom - status_height, client.right, client.bottom - status_height + 1}, line);
    fill(dc, {16, 16, 19, 38}, accent);
    label(dc, title_, {28, 0, 129, top}, L"TajsEngine", text);
    if (asset_browser_ && asset_rows_.empty()) {
        label(dc, body_, {18, top + 125, left - 14, top + 151}, L"Import a glTF mesh asset.", muted);
    }

    const int timing_width = timing_label_.empty() ? 0 : 178;
    auto view_title = project_name_.empty() ? scene_name_ : project_name_ + L" / " + scene_name_;
    if (dirty_) {
        view_title += L" *";
    }
    const int producer_end = center_.right - timing_width - 15;
    const int title_end = producer_label_.empty() ? producer_end : left + (producer_end - left) / 2;
    label(dc, heading_, {left + 15, top, title_end, center_.top}, view_title, text);
    label(dc, body_, {title_end + 8, top, producer_end, center_.top}, producer_label_, muted, DT_RIGHT);
    label(dc, body_, {center_.right - timing_width, top, center_.right - 15, center_.top}, timing_label_, accent, DT_RIGHT);
    const int side = center_.right + 15;
    label(dc, heading_, {left + 15, center_.bottom, left + 78, center_.bottom + bar}, L"Output", muted);
    fill(dc, {side, top + bar, client.right - 15, top + bar + 1}, line);
    if (panel_ != Panel::Inspector) {
        paint_settings(dc, side);
    } else if (selection_ == no_selection) {
        label(dc, heading_, {side, top + 52, client.right - 15, top + 76}, L"No selection", text);
        label(dc, body_, {side, top + 79, client.right - 15, top + 103}, L"Pick an object in the viewport or scene.", muted);
    } else {
        label(dc, heading_, {side, top + 52, client.right - 15, top + 80}, object_kind_, accent);
        const int position_y = top + (selection_ == light_selection ? 81 : 131);
        label(dc, heading_, {side, position_y, client.right - 15, position_y + 25},
              selection_ == light_selection ? L"Direction toward the light" : local_position_ ? L"Local position" : L"Position", text);
        const bool local_light = selection_ >= 0 && scene::is_local_light(object_shapes_[selection_]);
        if (selection_ == light_selection || local_light) {
            const int color_start = light_color_top(selection_);
            label(dc, heading_, {side, color_start, client.right - 15, color_start + 24}, L"Light color (linear)", text);
            for (int axis = 0; axis < 3; ++axis) {
                label(dc, body_, {side + axis * axis_pitch, color_start + 21, side + axis * axis_pitch + axis_width, color_start + 40},
                      std::wstring_view(L"RGB" + axis, 1), muted);
            }
            label(dc, body_, {side, color_start + 72, side + 122, color_start + 94},
                  local_light ? L"Intensity (cd)" : L"Illuminance (lx)", muted);
            if (local_light) {
                label(dc, body_, {side + 130, color_start + 72, client.right - 15, color_start + 94}, L"Range", muted);
            }
            if (local_light && object_shapes_[selection_] == scene::Shape::SpotLight) {
                label(dc, heading_, {side, top + 340, client.right - 15, top + 365}, L"Spot direction", text);
                for (int axis = 0; axis < 3; ++axis) {
                    label(dc, body_, {side + axis * axis_pitch, top + 360, side + axis * axis_pitch + axis_width, top + 381},
                          std::wstring_view(L"XYZ" + axis, 1), muted);
                }
                label(dc, body_, {side, top + 414, side + 122, top + 434}, L"Inner (\u00B0)", muted);
                label(dc, body_, {side + 130, top + 414, client.right - 15, top + 434}, L"Outer (\u00B0)", muted);
            }
        } else if (scene::has_geometry(object_shapes_[selection_])) {
            const auto shape = object_shapes_[selection_];
            const bool column = shape == scene::Shape::Column;
            const bool mesh = shape == scene::Shape::Mesh;
            label(dc, heading_, {side, top + 213, client.right - 15, top + 236},
                  mesh ? L"Scale" : L"Dimensions", text);
            label(dc, heading_, {side, top + 293, client.right - 15, top + 317}, L"Material", text);
            label(dc, body_, {side, top + 359, side + 122, top + 380}, L"Roughness", muted);
            label(dc, body_, {side + 130, top + 359, client.right - 15, top + 380}, L"Metallic", muted);
            const std::array dimensions = mesh ? std::array{L"X", L"Y", L"Z"}
                                               : std::array{column ? L"Radius" : L"Width", L"Height", L"Depth"};
            for (int axis = 0; axis < (column ? 2 : 3); ++axis) {
                label(dc, body_, {side + axis * axis_pitch, top + 234, side + axis * axis_pitch + axis_width, top + 254},
                      dimensions[axis], muted);
            }
        }
        const int axis_y = top + (selection_ == light_selection ? 103 : 153);
        for (int axis = 0; axis < 3; ++axis) {
            label(dc, body_, {side + axis * axis_pitch, axis_y, side + axis * axis_pitch + axis_width, axis_y + 21},
                  std::wstring(1, L"XYZ"[axis]), muted);
        }
    }
    const auto hint = move_tool_ ? L"Drag an object to move it on XZ" : L"Select in the viewport or scene";
    const auto info = !status_.empty() ? status_ : producer_status_.empty() ? std::wstring(hint) : producer_status_;
    label(dc, body_, {14, client.bottom - status_height, client.right / 2 + 70, client.bottom}, info, muted);
    label(dc, body_, {client.right / 2 + 75, client.bottom - status_height, client.right - 15, client.bottom},
          L"Right-drag to look   /   WASD to fly   /   Q E for height", muted, DT_RIGHT);
}

void Workspace::paint_settings(HDC dc, int side) const {
    const int end = side + side_content_width;
    const auto parameter = [&](RenderParameter parameter) {
        const auto &setting = render_settings[static_cast<unsigned>(parameter)];
        label(dc, body_, {side, setting.y, end - setting_value_width - 8, setting.y + 29}, setting.label, muted);
    };
    label(dc, heading_, {side, top + 52, end, top + 80}, L"Render settings", text);
    label(dc, body_, {side, top + 82, end, top + 107}, L"Saved with this scene", muted);
    switch (category_) {
        case SettingsCategory::Lighting:
            label(dc, heading_, {side, top + 171, end, top + 199}, L"Shadows", text);
            label(dc, body_, {side, top + 202, end, shadow_technique_y}, L"Technique", muted);
            parameter(RenderParameter::ShadowFilterScale);
            if (!IsWindowEnabled(render_fields_[static_cast<unsigned>(RenderParameter::ShadowFilterScale)])) {
                label(dc, body_, {side, top + 301, end, top + 326}, L"Filtered and contact-hardening only", muted);
            }
            fill(dc, {side, top + 329, end, top + 330}, line);
            label(dc, heading_, {side, top + 334, end, top + 360}, L"Environment", text);
            label(dc, body_, {side, top + 360, end, top + 386},
                  environment_.source.empty() ? L"Default sky" : environment_.source.filename().wstring(), muted);
            parameter(RenderParameter::EnvironmentStrength);
            parameter(RenderParameter::EnvironmentYaw);
            break;
        case SettingsCategory::Indirect:
            if (probe_settings_) {
                parameter(RenderParameter::ProbeSpacing);
                parameter(RenderParameter::ProbeRadius);
                parameter(RenderParameter::ProbeStrength);
            } else {
                parameter(RenderParameter::AoRadius);
                parameter(RenderParameter::AoIntensity);
                fill(dc, {side, top + 338, end, top + 339}, line);
                parameter(RenderParameter::ReflectionRange);
                parameter(RenderParameter::ReflectionStrength);
            }
            break;
        case SettingsCategory::Display:
            label(dc, heading_, {side, top + 171, end, top + 199}, L"Tone mapping", text);
            label(dc, body_, {side, exposure_y, side + 160, exposure_y + 29}, L"Exposure (EV)", muted);
            break;
        case SettingsCategory::Geometry:
            break;
        case SettingsCategory::Reference:
            parameter(RenderParameter::ReferenceSamples);
            parameter(RenderParameter::ReferenceBounces);
            break;
        case SettingsCategory::Camera:
            parameter(RenderParameter::CameraNear);
            parameter(RenderParameter::CameraFar);
            break;
    }
}

void Workspace::paint_control(const DRAWITEMSTRUCT &item) const {
    const HDC dc = item.hDC;
    if (item.CtlID == outliner_id || item.CtlID == asset_list_id) {
        fill(dc, item.rcItem, (item.itemState & ODS_SELECTED) ? selected_fill : panel);
        if (item.itemID == static_cast<UINT>(-1)) {
            return;
        }
        const LRESULT length = SendMessageW(item.hwndItem, LB_GETTEXTLEN, item.itemID, 0);
        if (length < 0) {
            return;
        }
        std::wstring value(static_cast<std::size_t>(length) + 1, L'\0');
        SendMessageW(item.hwndItem, LB_GETTEXT, item.itemID, reinterpret_cast<LPARAM>(value.data()));
        value.resize(static_cast<std::size_t>(length));
        const auto rect = item.rcItem;
        std::wstring_view glyph = item.CtlID == asset_list_id ? L"\u25c7" : L"\u2600";
        int indent = 0;
        if (item.CtlID == outliner_id && item.itemID > 0 && item.itemID - 1 < hierarchy_.size()) {
            const auto &entry = hierarchy_[item.itemID - 1];
            glyph = shape_glyphs[static_cast<unsigned>(object_shapes_[entry.object])];
            indent = static_cast<int>(std::min(entry.depth, 9U)) * 12;
        }
        label(dc, body_, {rect.left + 10 + indent, rect.top, rect.left + 30 + indent, rect.bottom}, glyph,
              (item.itemState & ODS_SELECTED) ? accent : muted);
        label(dc, body_, {rect.left + 32 + indent, rect.top, rect.right - 5, rect.bottom}, value, text);
    } else if (item.CtlID == output_id || item.CtlID == technique_id || item.CtlID == settings_category_id) {
        const auto combo_handle = item.hwndItem;
        const auto rect = item.rcItem;
        const auto chosen = item.itemState & ODS_SELECTED;
        fill(dc, rect, chosen ? selected_fill : control_fill);
        if (item.itemID != static_cast<UINT>(-1)) {
            wchar_t value[128]{};
            SendMessageW(combo_handle, CB_GETLBTEXT, item.itemID, reinterpret_cast<LPARAM>(value));
            label(dc, body_, {rect.left + 8, rect.top, rect.right - 5, rect.bottom}, value, text);
        }
        if (item.itemState & ODS_COMBOBOXEDIT) {
            if (item.itemState & ODS_FOCUS) {
                fill(dc, {rect.left + 2, rect.bottom - 2, rect.right - 2, rect.bottom - 1}, accent);
            }
            return;
        }
    } else {
        const auto action = static_cast<Action>(item.CtlID);
        const std::array toggles{
            std::pair{Action::ToggleOcclusion, frame_.ambient_occlusion},
            std::pair{Action::ToggleRayOcclusion, frame_.ray_ambient_occlusion},
            std::pair{Action::ToggleReflections, frame_.screen_reflections},
            std::pair{Action::ToggleHybridReflections, frame_.hybrid_reflections},
            std::pair{Action::ToggleTemporalAntialiasing, frame_.temporal_antialiasing},
            std::pair{Action::ToggleDiffuseProbes, frame_.diffuse_probes},
            std::pair{Action::ToggleLightShadows, light_shadows_},
            std::pair{Action::ToggleGpuCulling, frame_.gpu_frustum_culling}
        };
        const auto toggle = std::ranges::find(toggles, action, &std::pair<Action, bool>::first);
        const bool active = action == (move_tool_ ? Action::MoveTool : Action::SelectTool) ||
                            action == (asset_browser_ ? Action::ShowAssets : Action::ShowOutliner) ||
                            (action == Action::Inspector && panel_ == Panel::Inspector) ||
                            (action == Action::Settings && panel_ == Panel::SceneSettings) ||
                            item.CtlID == (probe_settings_ ? indirect_probes_id : indirect_effects_id);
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
        if (toggle != toggles.end()) {
            label(dc, body_, {rect.left + 10, rect.top, rect.right - 51, rect.bottom}, value, text);
            label(dc, heading_, {rect.right - 45, rect.top, rect.right - 10, rect.bottom},
                  toggle->second ? L"On" : L"Off", toggle->second ? accent : muted, DT_RIGHT);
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

void Workspace::set_scene(const scene::SceneDocument &document) {
    const auto scroll = SendMessageW(outliner_, LB_GETTOPINDEX, 0, 0);
    SendMessageW(outliner_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(outliner_, LB_RESETCONTENT, 0, 0);
    SendMessageW(outliner_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Directional light"));
    object_shapes_.clear();
    object_shapes_.reserve(document.objects.size());
    count_ = static_cast<unsigned>(document.objects.size());
    for (const auto &object : document.objects) {
        object_shapes_.push_back(object.shape);
    }
    hierarchy_ = scene_outliner(document);
    for (const auto &entry : hierarchy_) {
        const auto &object = document.objects[entry.object];
        const auto value = object.name.empty() ? std::wstring(shape_labels[static_cast<unsigned>(object.shape)]) + L" " +
                                                   std::to_wstring(entry.object + 1) : wide(object.name);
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
    ShowWindow(field, visible && panel_ == Panel::Inspector ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void Workspace::set_inspector(const scene::SceneDocument &document, int selection) {
    selection_ = selection;
    int row = selection == light_selection ? 0 : -1;
    if (selection >= 0) {
        const auto entry = std::ranges::find(hierarchy_, static_cast<std::size_t>(selection), &OutlinerEntry::object);
        if (entry != hierarchy_.end()) {
            row = static_cast<int>(entry - hierarchy_.begin()) + 1;
        }
    }
    SendMessageW(outliner_, LB_SETCURSEL, row, 0);
    const auto *object = selection >= 0 ? &document.objects[selection] : nullptr;
    local_position_ = object && object->parent != 0;
    const auto position = object ? object->position : document.direction_to_light;
    const auto size = object ? object->size : DirectX::XMFLOAT3{};
    const bool local_light = object && scene::is_local_light(object->shape);
    const bool show_light = local_light || selection == light_selection;
    const bool spotlight = local_light && object->shape == scene::Shape::SpotLight;
    const bool surface = object && scene::has_geometry(object->shape);
    const auto position_text = [&](float value) {
        return object ? scene::format_distance_meters(value, always_meters_) : display_number(value);
    };
    const auto size_text = [&](float value) {
        return object && object->shape == scene::Shape::Mesh ? display_number(value) : scene::format_distance_meters(value, always_meters_);
    };
    object_kind_ = selection == light_selection ? L"Directional light" :
                   object ? shape_labels[static_cast<unsigned>(object->shape)] : L"";
    set_field(Field::Name, object ? wide(object->name) : L"", object != nullptr);
    set_field(Field::X, position_text(position.x), selection != no_selection);
    set_field(Field::Y, position_text(position.y), selection != no_selection);
    set_field(Field::Z, position_text(position.z), selection != no_selection);
    set_field(Field::Width, size_text(size.x), surface);
    set_field(Field::Height, size_text(size.y), surface);
    set_field(Field::Depth, size_text(size.z), surface && object->shape != scene::Shape::Column);
    set_field(Field::Roughness, surface ? display_number(object->material.roughness) : L"", surface);
    set_field(Field::Metallic, surface ? display_number(object->material.metallic) : L"", surface);
    color_ = surface ? swatch(object->material.base_color) : 0;
    const auto light_color = local_light ? object->light.color : document.directional_color;
    set_field(Field::LightRed, display_number(light_color.x), show_light);
    set_field(Field::LightGreen, display_number(light_color.y), show_light);
    set_field(Field::LightBlue, display_number(light_color.z), show_light);
    set_field(Field::LightIntensity, display_number(local_light ? object->light.intensity : document.directional_intensity),
              show_light);
    set_field(Field::LightRange, local_light ? scene::format_distance_meters(object->light.range, always_meters_) : L"", local_light);
    set_field(Field::LightDirectionX, spotlight ? display_number(object->light.direction.x) : L"", spotlight);
    set_field(Field::LightDirectionY, spotlight ? display_number(object->light.direction.y) : L"", spotlight);
    set_field(Field::LightDirectionZ, spotlight ? display_number(object->light.direction.z) : L"", spotlight);
    set_field(Field::SpotInner, spotlight ? display_number(object->light.inner_degrees) : L"", spotlight);
    set_field(Field::SpotOuter, spotlight ? display_number(object->light.outer_degrees) : L"", spotlight);
    light_shadows_ = local_light && object->light.shadows;
    sync_panels();
    EnableWindow(button_handle(Action::DeleteObject), object != nullptr);
    EnableWindow(button_handle(Action::ChooseParent), object != nullptr);
    layout();
    InvalidateRect(button_handle(Action::OpenColor), nullptr, FALSE);
    InvalidateRect(button_handle(Action::ToggleLightShadows), nullptr, FALSE);
}

void Workspace::update_drag(DirectX::XMFLOAT3 local_position, bool dirty) {
    const auto focused = GetFocus();
    const float coordinates[] = {local_position.x, local_position.y, local_position.z};
    const auto first = static_cast<unsigned>(Field::X);
    for (unsigned axis = 0; axis < std::size(coordinates); ++axis) {
        const auto field = fields_[first + axis];
        if (field == focused) {
            continue;
        }
        wchar_t current[64]{};
        GetWindowTextW(field, current, static_cast<int>(std::size(current)));
        const auto formatted = scene::format_distance_meters(coordinates[axis], always_meters_);
        if (formatted != current) {
            SetWindowTextW(field, formatted.c_str());
        }
    }
    if (dirty_ != dirty) {
        dirty_ = dirty;
        update_title();
        invalidate_viewport_header();
    }
}

void Workspace::set_view(std::wstring scene_name, std::wstring project_name, bool dirty, bool move_tool, bool can_undo, bool can_redo,
                         FrameOptions frame, const EditorPreferences &preferences, const scene::SceneDocument &document) {
    const bool title_changed = scene_name_ != scene_name || dirty_ != dirty;
    scene_name_ = std::move(scene_name);
    dirty_ = dirty;
    project_name_ = std::move(project_name);
    move_tool_ = move_tool;
    frame_ = frame;
    gpu_timings_ = preferences.gpu_timings;
    always_meters_ = preferences.always_meters;
    environment_ = document.environment;
    camera_near_m_ = document.camera.near_distance_m;
    camera_far_m_ = document.camera.far_distance_m;
    if (title_changed) {
        update_title();
    }
    EnableWindow(button_handle(Action::Undo), can_undo);
    EnableWindow(button_handle(Action::Redo), can_redo);
    const auto selected_output = std::ranges::find(viewport_outputs, frame_.output);
    SendMessageW(output_choice_, CB_SETCURSEL, selected_output - viewport_outputs.begin(), 0);
    SendMessageW(technique_choice_, CB_SETCURSEL, static_cast<unsigned>(frame_.technique), 0);
    refresh_settings();
    if (!gpu_timings_ && frame_.output != Output::PathReference) {
        timing_label_.clear();
    }
    for (const auto &item : buttons_) {
        InvalidateRect(item.handle, nullptr, FALSE);
    }
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::update_title() {
    window_.title(scene_name_ + (dirty_ ? L" * - TajsEngine" : L" - TajsEngine"));
}

void Workspace::invalidate_viewport_header() const {
    const RECT header{center_.left, top, center_.right, center_.top};
    InvalidateRect(window_.handle(), &header, FALSE);
}

void Workspace::invalidate_status() const {
    RECT status{};
    GetClientRect(window_.handle(), &status);
    status.top = std::max(0L, status.bottom - status_height);
    InvalidateRect(window_.handle(), &status, FALSE);
}

void Workspace::set_status(std::wstring value) {
    if (status_ != value) {
        status_ = std::move(value);
        invalidate_status();
    }
}

void Workspace::set_timings(const PassTimings &timings, const FramePlan &plan, unsigned path_samples, float fps) {
    std::wstring timing;
    if (plan.available() && plan.requested.output == Output::PathReference) {
        timing = std::format(L"{}/{} spp", path_samples, plan.requested.reference_samples);
    }
    if (plan.available() && gpu_timings_) {
        if (!timing.empty()) {
            timing += L" / ";
        }
        const auto &values = timings.milliseconds;
        const auto stage = outputs[static_cast<unsigned>(plan.requested.output)].stage;
        const bool full_view = plan.requested.output == Output::Lighting || plan.requested.output == Output::PathReference;
        const double duration = full_view ? std::accumulate(values.begin(), values.end(), 0.0) : timings.stage(stage);
        timing += std::format(L"GPU {:.2f} ms", duration);
        if (fps > 0.0f && plan.requested.output != Output::PathReference) {
            timing += std::format(L" / {:.0f} FPS", fps);
        }
    }

    std::wstring producer(provider_label(plan.output_producer.effective));
    if (plan.requested.output == Output::Lighting && plan.visibility.effective != FrameProvider::Unavailable) {
        producer += L" / ";
        producer += provider_label(plan.visibility.effective);
    }
    std::wstring fallback;
    const ProviderChoice choices[] = {plan.output_producer, plan.visibility, plan.occlusion, plan.reflections, plan.diffuse};
    for (const auto &choice : choices) {
        if (choice.fallback != FrameFallback::None) {
            fallback = std::format(L"{} · {}", provider_label(choice.requested), fallback_label(choice.fallback));
            break;
        }
    }
    if (timing_label_ != timing || producer_label_ != producer) {
        timing_label_ = std::move(timing);
        producer_label_ = std::move(producer);
        invalidate_viewport_header();
    }
    if (producer_status_ != fallback) {
        producer_status_ = std::move(fallback);
        if (status_.empty()) {
            invalidate_status();
        }
    }
}

void Workspace::show_panel(Panel page) {
    if (panel_ == page) {
        return;
    }
    panel_ = page;
    sync_panels();
    InvalidateRect(button_handle(Action::Inspector), nullptr, FALSE);
    InvalidateRect(button_handle(Action::Settings), nullptr, FALSE);
    InvalidateRect(button_handle(Action::EditorSettings), nullptr, FALSE);
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::sync_panels() {
    const bool inspect = panel_ == Panel::Inspector;
    for (unsigned index = 0; index < fields_.size(); ++index) {
        ShowWindow(fields_[index], inspect && field_visible_[index] ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    ShowWindow(button_handle(Action::UseCamera), inspect ? SW_SHOWNOACTIVATE : SW_HIDE);
    const bool local_light = selection_ >= 0 && scene::is_local_light(object_shapes_[selection_]);
    ShowWindow(button_handle(Action::OpenColor), inspect && selection_ >= 0 && scene::has_geometry(object_shapes_[selection_]) ? SW_SHOWNOACTIVATE : SW_HIDE);
    ShowWindow(button_handle(Action::ToggleLightShadows), inspect && local_light ? SW_SHOWNOACTIVATE : SW_HIDE);
    const bool scene_visible = panel_ == Panel::SceneSettings;
    const bool lighting = scene_visible && category_ == SettingsCategory::Lighting;
    const bool indirect = scene_visible && category_ == SettingsCategory::Indirect;
    const bool effects = indirect && !probe_settings_;
    const bool probes = indirect && probe_settings_;
    const bool display = scene_visible && category_ == SettingsCategory::Display;
    const bool geometry = scene_visible && category_ == SettingsCategory::Geometry;
    const bool reference = scene_visible && category_ == SettingsCategory::Reference;
    const bool camera = scene_visible && category_ == SettingsCategory::Camera;
    const auto show = [](HWND control, bool visible) {
        ShowWindow(control, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
    };
    show(indirect_effects_, indirect);
    show(indirect_probes_, indirect);
    show(settings_category_, scene_visible);
    show(technique_choice_, lighting);
    for (unsigned index = 0; index < render_fields_.size(); ++index) {
        bool visible;
        switch (static_cast<RenderParameter>(index)) {
            case RenderParameter::ShadowFilterScale:
            case RenderParameter::EnvironmentStrength:
            case RenderParameter::EnvironmentYaw: visible = lighting; break;
            case RenderParameter::ReferenceSamples:
            case RenderParameter::ReferenceBounces: visible = reference; break;
            case RenderParameter::CameraNear:
            case RenderParameter::CameraFar: visible = camera; break;
            case RenderParameter::ProbeSpacing:
            case RenderParameter::ProbeRadius:
            case RenderParameter::ProbeStrength: visible = probes; break;
            default: visible = effects; break;
        }
        show(render_fields_[index], visible);
    }
    show(button_handle(Action::ChooseEnvironment), lighting);
    show(button_handle(Action::ClearEnvironment), lighting);
    show(exposure_field_, display);
    show(button_handle(Action::ToggleOcclusion), effects);
    show(button_handle(Action::ToggleRayOcclusion), effects);
    show(button_handle(Action::ToggleReflections), effects);
    show(button_handle(Action::ToggleHybridReflections), effects);
    show(button_handle(Action::ToggleDiffuseProbes), probes);
    show(button_handle(Action::ToggleTemporalAntialiasing), display);
    show(button_handle(Action::ToggleGpuCulling), geometry);
    show(button_handle(Action::ResetSettings), scene_visible);
}

void Workspace::refresh_settings() {
    const auto focused = GetFocus();
    if (focused != exposure_field_) {
        SetWindowTextW(exposure_field_, display_number(frame_.exposure_ev).c_str());
    }
    for (unsigned index = 0; index < render_fields_.size(); ++index) {
        const auto field = render_fields_[index];
        if (focused != field) {
            SetWindowTextW(field, render_parameter_text(index).c_str());
        }
    }
    const auto enable = [&](RenderParameter parameter, bool enabled) {
        EnableWindow(render_fields_[static_cast<unsigned>(parameter)], enabled);
    };
    enable(RenderParameter::AoRadius, frame_.ambient_occlusion);
    enable(RenderParameter::AoIntensity, frame_.ambient_occlusion);
    EnableWindow(button_handle(Action::ToggleRayOcclusion), frame_.ambient_occlusion);
    enable(RenderParameter::ReflectionRange, frame_.screen_reflections);
    enable(RenderParameter::ReflectionStrength, frame_.screen_reflections);
    EnableWindow(button_handle(Action::ToggleHybridReflections), frame_.screen_reflections || frame_.output == Output::Reflections);
    EnableWindow(button_handle(Action::ToggleTemporalAntialiasing), frame_.output != Output::PathReference);
    const bool probe_controls = frame_.diffuse_probes || frame_.output == Output::ProbeDiffuse;
    enable(RenderParameter::ProbeSpacing, probe_controls);
    enable(RenderParameter::ProbeRadius, probe_controls);
    enable(RenderParameter::ProbeStrength, probe_controls);
    enable(RenderParameter::ShadowFilterScale, frame_.technique == Technique::Filtered || frame_.technique == Technique::Soft);
    const bool loaded = !environment_.source.empty();
    enable(RenderParameter::EnvironmentStrength, loaded);
    enable(RenderParameter::EnvironmentYaw, loaded);
    EnableWindow(button_handle(Action::ClearEnvironment), loaded);
}

float Workspace::render_parameter_value(unsigned index) const {
    switch (static_cast<RenderParameter>(index)) {
        case RenderParameter::EnvironmentStrength: return environment_.strength;
        case RenderParameter::EnvironmentYaw: return environment_.yaw_degrees;
        case RenderParameter::ReferenceSamples: return static_cast<float>(frame_.reference_samples);
        case RenderParameter::ReferenceBounces: return static_cast<float>(frame_.reference_bounces);
        case RenderParameter::CameraNear: return camera_near_m_;
        case RenderParameter::CameraFar: return camera_far_m_;
        default: return frame_.*render_settings[index].value;
    }
}

std::wstring Workspace::render_parameter_text(unsigned index) const {
    const auto value = render_parameter_value(index);
    return render_settings[index].distance ? scene::format_distance_meters(value, always_meters_) : display_number(value);
}

void Workspace::show_parent_menu(const scene::SceneDocument &document, int selection) {
    if (selection < 0) {
        return;
    }
    const auto index = static_cast<std::size_t>(selection);
    const auto selected = std::ranges::find(hierarchy_, index, &OutlinerEntry::object);
    if (selected == hierarchy_.end()) {
        return;
    }
    const auto current_parent = document.objects[index].parent;
    const auto menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (current_parent == 0 ? MF_CHECKED : 0), 1, L"Scene root");
    const auto subtree_end = std::find_if(selected + 1, hierarchy_.end(), [&](const auto &entry) {
        return entry.depth <= selected->depth;
    });
    for (auto entry = hierarchy_.begin(); entry != hierarchy_.end(); ++entry) {
        if (entry >= selected && entry < subtree_end) {
            continue;
        }
        const auto &object = document.objects[entry->object];
        auto label = std::wstring(std::min(entry->depth, 9U) * 2, L' ');
        label += object.name.empty() ? std::wstring(shape_labels[static_cast<unsigned>(object.shape)]) + L" " +
                                           std::to_wstring(entry->object + 1) : wide(object.name);
        AppendMenuW(menu, MF_STRING | (current_parent == object.id ? MF_CHECKED : 0), entry->object + 2, label.c_str());
    }
    RECT anchor{};
    GetWindowRect(button_handle(Action::ChooseParent), &anchor);
    const auto picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom,
                                      0, window_.handle(), nullptr);
    DestroyMenu(menu);
    if (picked != 0) {
        events_.push_back({Action::SetParent, static_cast<int>(picked) - 2});
    }
}

void Workspace::show_open_menu() {
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, number(Action::OpenFile), L"Open...\tCtrl+O");
    AppendMenuW(menu, MF_STRING, number(Action::NewScene), L"New Scene");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, number(Action::SaveProject), L"Save project...");
    AppendMenuW(menu, MF_STRING, number(Action::OpenLab), L"Open Lab Project");

    RECT source{};
    GetWindowRect(button_handle(Action::Open), &source);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, source.left, source.bottom,
                                       0, window_.handle(), nullptr);
    DestroyMenu(menu);
    if (chosen) {
        events_.push_back({static_cast<Action>(chosen)});
    }
}

void Workspace::show_project_scenes(const scene::Project &project, const std::filesystem::path &active_scene) {
    const HMENU menu = CreatePopupMenu();
    if (project.scenes.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No scenes in this project");
    }
    for (unsigned index = 0; index < project.scenes.size(); ++index) {
        const auto &path = project.scenes[index];
        auto title = path.filename().wstring();
        if (path == project.startup_scene) {
            title += L" (startup)";
        }
        std::size_t position = 0;
        while ((position = title.find(L'&', position)) != std::wstring::npos) {
            title.insert(position, 1, L'&');
            position += 2;
        }
        AppendMenuW(menu, MF_STRING | (path == active_scene ? MF_CHECKED : 0), index + 1, title.c_str());
    }
    RECT anchor{};
    GetWindowRect(button_handle(Action::ProjectScenes), &anchor);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom,
                                      0, window_.handle(), nullptr);
    DestroyMenu(menu);
    if (chosen != 0) {
        events_.push_back({Action::OpenProjectScene, static_cast<int>(chosen - 1)});
    }
}

void Workspace::show_asset_browser(bool visible) {
    asset_browser_ = visible;
    sync_asset_browser();
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::set_assets(const scene::Project &project, scene::AssetId selected) {
    const auto scroll = SendMessageW(asset_list_, LB_GETTOPINDEX, 0, 0);
    SendMessageW(asset_list_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(asset_list_, LB_RESETCONTENT, 0, 0);
    asset_rows_.clear();
    for (const auto &asset : project.assets) {
        const auto name = asset.source.filename().wstring();
        const auto row = SendMessageW(asset_list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        if (row < 0) {
            break;
        }
        asset_rows_.push_back(asset.id);
        if (asset.id == selected) {
            SendMessageW(asset_list_, LB_SETCURSEL, row, 0);
        }
    }
    SendMessageW(asset_list_, LB_SETTOPINDEX, scroll, 0);
    SendMessageW(asset_list_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(asset_list_, nullptr, TRUE);
    sync_asset_browser();
}

void Workspace::set_assets_busy(bool busy) {
    assets_busy_ = busy;
    sync_asset_browser();
}

scene::AssetId Workspace::selected_asset() const {
    const auto row = SendMessageW(asset_list_, LB_GETCURSEL, 0, 0);
    return row >= 0 && static_cast<std::size_t>(row) < asset_rows_.size() ? asset_rows_[row] : 0;
}

void Workspace::sync_asset_browser() {
    const auto assets = asset_browser_ ? SW_SHOWNA : SW_HIDE;
    const auto outliner = asset_browser_ ? SW_HIDE : SW_SHOWNA;
    for (const auto action : {Action::AddBox, Action::AddColumn, Action::AddPointLight, Action::AddSpotLight,
                              Action::AddGroup, Action::ChooseParent, Action::DeleteObject}) {
        ShowWindow(button_handle(action), outliner);
    }
    for (const auto action : {Action::ImportAsset, Action::PlaceAsset, Action::ReimportAsset}) {
        ShowWindow(button_handle(action), assets);
        EnableWindow(button_handle(action), !assets_busy_ && (action == Action::ImportAsset || selected_asset() != 0));
    }
    ShowWindow(outliner_, outliner);
    ShowWindow(asset_list_, asset_rows_.empty() ? SW_HIDE : assets);
    InvalidateRect(button_handle(Action::ShowOutliner), nullptr, TRUE);
    InvalidateRect(button_handle(Action::ShowAssets), nullptr, TRUE);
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
            if (id >= render_subclass_base) {
                SetWindowTextW(field, workspace.render_parameter_text(static_cast<unsigned>(id - render_subclass_base)).c_str());
            } else {
                workspace.events_.push_back({id == exposure_subclass ? Action::CancelExposure : Action::CancelField,
                                         static_cast<int>(id)});
            }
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
