#include "editor/workspace.h"
#include "editor/editor_theme.h"

#include "editor/scene_tools.h"
#include "engine/scene/units.h"

#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
using namespace renderer;

constexpr COLORREF frame_color = theme::chrome;
constexpr COLORREF panel = theme::panel;
constexpr COLORREF control_fill = theme::field;
constexpr COLORREF line = theme::border;
constexpr COLORREF text = theme::text;
constexpr COLORREF muted = theme::muted;
constexpr COLORREF accent = theme::accent;
constexpr COLORREF selected_fill = theme::selected;

constexpr int toolbar_height = WorkspaceLayout::toolbar_height;
constexpr int top = WorkspaceLayout::dock_top;
constexpr int bar = WorkspaceLayout::viewport_bar_height;
constexpr int status_height = WorkspaceLayout::status_height;
constexpr int pane_padding = 14;
constexpr int setting_value_width = 102;
constexpr unsigned outliner_id = 450;
constexpr unsigned technique_id = 452;
constexpr unsigned exposure_id = 453;
constexpr unsigned settings_category_id = 454;
constexpr unsigned indirect_effects_id = 457;
constexpr unsigned indirect_probes_id = 458;
constexpr unsigned asset_list_id = 459;
constexpr unsigned outliner_search_id = 460;
constexpr unsigned asset_search_id = 461;
constexpr unsigned optical_choice_id = 462;
constexpr unsigned texture_group_id = 463;
constexpr unsigned render_field_base = 470;
constexpr unsigned field_base = 500;
constexpr unsigned material_field_base = 700;
constexpr int visibility_width = 34;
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
    RenderSetting{L"Strength", &FrameOptions::reflection_strength, top + 461},
    RenderSetting{L"Filter scale", &FrameOptions::shadow_filter_scale, top + 270},
    RenderSetting{L"Scale (cd/m\u00B2)", nullptr, top + 430},
    RenderSetting{L"Yaw (\u00B0)", nullptr, top + 461},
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
constexpr std::array emission_fields{Field::EmissionRed, Field::EmissionGreen, Field::EmissionBlue};
using scene::MaterialProperty;
struct MaterialFieldPair {
    Field left, right;
    MaterialProperty left_property, right_property;
    int y;
};
constexpr std::array material_pairs{
    MaterialFieldPair{Field::Roughness, Field::Metallic, MaterialProperty::Roughness, MaterialProperty::Metallic, 198},
    MaterialFieldPair{Field::Opacity, Field::AlphaCutoff, MaterialProperty::Opacity, MaterialProperty::AlphaCutoff, 251},
    MaterialFieldPair{Field::NormalScale, Field::OcclusionStrength, MaterialProperty::NormalScale, MaterialProperty::OcclusionStrength, 304},
};
constexpr std::array material_labels{L"Base color", L"Roughness", L"Metallic", L"Emission", L"Mask opacity",
                                     L"Mask cutoff (0 off)", L"Normal map scale", L"Occlusion weight", L"Double-sided",
                                     L"Index of refraction", L"Specular strength", L"Specular color",
                                     L"Coat strength", L"Coat roughness", L"Coat normal scale",
                                     L"Sheen color", L"Sheen roughness", L"Transmission", L"Thickness",
                                     L"Attenuation color", L"Attenuation distance", L"Diffuse transmission",
                                     L"Diffuse transmission color", L"Dispersion", L"Unlit",
                                     L"Base color map", L"Metallic / roughness map", L"Normal map", L"Occlusion map",
                                     L"Emission map", L"Specular strength map", L"Specular color map", L"Coat strength map",
                                     L"Coat roughness map", L"Coat normal map", L"Sheen color map", L"Sheen roughness map",
                                     L"Transmission map", L"Thickness map", L"Diffuse transmission map",
                                     L"Diffuse transmission color map"};
static_assert(material_labels.size() == static_cast<unsigned>(MaterialProperty::Count));
constexpr std::array material_texture_buttons{Action::MaterialBaseColorTexture, Action::MaterialMetallicRoughnessTexture,
    Action::MaterialNormalTexture, Action::MaterialOcclusionTexture, Action::MaterialEmissiveTexture};
constexpr auto first_texture_property = static_cast<unsigned>(MaterialProperty::BaseColorTexture);
struct TextureGroup {
    const wchar_t *label;
    unsigned first;
    unsigned count;
};
constexpr std::array texture_groups{
    TextureGroup{L"Base surface", 0, 5}, TextureGroup{L"Specular and coat", 5, 5},
    TextureGroup{L"Sheen", 10, 2}, TextureGroup{L"Transmission", 12, 4},
};
static_assert(texture_groups.back().first + texture_groups.back().count == scene::material_texture_count);
constexpr auto optical_field = static_cast<unsigned>(Field::OpticalX);

bool optical_distance(MaterialProperty property) {
    return property == MaterialProperty::Thickness || property == MaterialProperty::AttenuationDistance;
}

constexpr unsigned edit_field_id(unsigned index) {
    constexpr auto first_material_field = static_cast<unsigned>(Field::Opacity);
    return index < first_material_field ? field_base + index : material_field_base + index - first_material_field;
}

int light_color_top(int selection) {
    return top + (selection == light_selection ? 163 : 213);
}

unsigned number(Action action) {
    return static_cast<unsigned>(action);
}

using theme::fill;
using theme::label;
using theme::rounded;

void visibility_icon(HDC dc, RECT row, bool hidden) {
    const int x = row.right - visibility_width / 2;
    const int y = (row.top + row.bottom) / 2;
    const auto old_pen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    SetDCPenColor(dc, hidden ? muted : theme::live);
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

std::wstring control_text(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring result(static_cast<std::size_t>(length) + 1, L'\0');
    result.resize(GetWindowTextW(control, result.data(), length + 1));
    return result;
}

bool contains(std::wstring_view value, std::wstring_view query) {
    for (std::size_t offset = 0; offset + query.size() <= value.size(); ++offset) {
        const auto length = static_cast<int>(query.size());
        if (query.empty() || CompareStringOrdinal(value.data() + offset, length, query.data(), length, TRUE) == CSTR_EQUAL) {
            return true;
        }
    }
    return false;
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

class WorkspacePositions {
public:
    void place(HWND handle, int x, int y, int width, int height) {
        windows_.push_back({handle, x, y, width, height});
    }

    void apply() const {
        constexpr UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS;
        auto batch = BeginDeferWindowPos(static_cast<int>(windows_.size()));
        if (batch) {
            for (const auto &window : windows_) {
                batch = DeferWindowPos(batch, window.handle, nullptr, window.x, window.y,
                                       window.width, window.height, flags);
                if (!batch) {
                    break;
                }
            }
            if (batch && EndDeferWindowPos(batch)) {
                return;
            }
        }
        for (const auto &window : windows_) {
            SetWindowPos(window.handle, nullptr, window.x, window.y, window.width, window.height, flags);
        }
    }

private:
    struct Position {
        HWND handle;
        int x, y, width, height;
    };
    std::vector<Position> windows_;
};

Workspace::Workspace(platform::Window &window) : window_(window) {
    theme::title_bar(window_.handle());
    body_ = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                       CLEARTYPE_QUALITY, 0, theme::font);
    heading_ = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                          CLEARTYPE_QUALITY, 0, theme::font);
    title_ = CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                        CLEARTYPE_QUALITY, 0, theme::font);
    field_background_ = CreateSolidBrush(control_fill);
    panel_background_ = CreateSolidBrush(panel);

    window_.set_handler([this](UINT type, WPARAM wparam, LPARAM lparam) {
        return message(type, wparam, lparam);
    });
    try {
        button(Action::Open, L"File");
        button(Action::AddMenu, L"+ Add");
        button(Action::LayoutMenu, L"Layout");
        button(Action::ToggleViewportFocus, L"Focus view");
        button(Action::FrameSelection, L"Frame");
        button(Action::Save, L"Save");
        button(Action::Undo, L"Undo");
        button(Action::Redo, L"Redo");
        button(Action::SelectTool, L"Select");
        button(Action::MoveTool, L"Move");
        button(Action::ViewModeMenu, L"Final lighting");
        button(Action::Capture, L"Save PNG");
        button(Action::Inspector, L"Details");
        button(Action::Settings, L"Scene settings");
        button(Action::EditorSettings, L"Settings");
        button(Action::ProjectScenes, L"Scenes");
        button(Action::ShowAssets, L"Content");
        button(Action::ToggleOutputLog, L"Output Log");
        button(Action::ImportAsset, L"Import");
        button(Action::PlaceAsset, L"Place");
        button(Action::ReimportAsset, L"Reimport");
        button(Action::ChooseParent, L"Parent");
        button(Action::DeleteObject, L"Delete");
        button(Action::OpenColor, L"Base color");
        button(Action::EditMaterial, L"Edit material...");
        button(Action::MaterialSurface, L"Surface");
        button(Action::MaterialOptics, L"Optics");
        button(Action::MaterialTextures, L"Textures");
        button(Action::ToggleOpticalValue, L"Unlit");
        button(Action::ToggleMaterialSidedness, L"Double-sided");
        button(Action::ResetMaterial, L"Reset overrides...");
        for (const auto action : material_texture_buttons) {
            button(action, L"");
        }
        optical_choice_ = combo(optical_choice_id);
        for (unsigned index = first_optical_property; index < first_optical_property + optical_property_count; ++index) {
            SendMessageW(optical_choice_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(material_labels[index]));
        }
        SendMessageW(optical_choice_, CB_SETCURSEL, 0, 0);
        texture_group_ = combo(texture_group_id);
        for (const auto &group : texture_groups) {
            SendMessageW(texture_group_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(group.label));
        }
        SendMessageW(texture_group_, CB_SETCURSEL, 0, 0);
        button(Action::ToggleLightShadows, L"Cast shadows");
        button(Action::UseCamera, L"Set scene camera");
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
        theme::style_scrollbars(outliner_);
        SendMessageW(outliner_, LB_SETITEMHEIGHT, 0, 28);
        SetWindowSubclass(outliner_, outliner_message, 1, reinterpret_cast<DWORD_PTR>(this));
        asset_list_ = control(L"LISTBOX", L"", asset_list_id, LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
                             LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
        theme::style_scrollbars(asset_list_);
        SendMessageW(asset_list_, LB_SETITEMHEIGHT, 0, 28);
        const auto search = [&](unsigned id, const wchar_t *hint) {
            const auto handle = control(L"EDIT", L"", id, ES_AUTOHSCROLL | WS_TABSTOP);
            SendMessageW(handle, EM_SETLIMITTEXT, 128, 0);
            SendMessageW(handle, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
            SendMessageW(handle, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(hint));
            SetWindowSubclass(handle, theme::search_message, 1, reinterpret_cast<DWORD_PTR>(hint));
            return handle;
        };
        outliner_search_ = search(outliner_search_id, L"Find objects");
        asset_search_ = search(asset_search_id, L"Find assets");
        for (unsigned index = 0; index < fields_.size(); ++index) {
            HWND field = control(L"EDIT", L"", edit_field_id(index), ES_AUTOHSCROLL | WS_TABSTOP);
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
            {FVIRTKEY | FCONTROL, 'F', static_cast<WORD>(number(Action::SearchOutliner))},
            {FVIRTKEY | FCONTROL, 'L', static_cast<WORD>(number(Action::ToggleOutputLog))},
            {FVIRTKEY | FCONTROL, VK_SPACE, static_cast<WORD>(number(Action::ShowAssets))},
            {FVIRTKEY, VK_F7, static_cast<WORD>(number(Action::ViewModeMenu))},
            {FVIRTKEY, VK_F11, static_cast<WORD>(number(Action::ToggleViewportFocus))},
            {FVIRTKEY, VK_F12, static_cast<WORD>(number(Action::Capture))}
        };
        window_.set_shortcuts(shortcuts);
        output_log_.create(window_.handle(), body_, heading_);
        scene_tabs_.create(window_.handle(), body_, [this](int index) { events_.push_back({Action::OpenProjectScene, index}); },
                           [this] { events_.push_back({Action::ProjectScenes, 1}); });
        sync_panels();
        sync_asset_browser();
        layout();
    } catch (...) {
        window_.set_handler({});
        scene_tabs_.close();
        output_log_.close();
        DeleteObject(body_);
        DeleteObject(heading_);
        DeleteObject(title_);
        DeleteObject(field_background_);
        DeleteObject(panel_background_);
        throw;
    }
}

Workspace::~Workspace() {
    view_picker_.close();
    scene_tabs_.close();
    output_log_.close();
    window_.set_handler({});
    RemoveWindowSubclass(outliner_, outliner_message, 1);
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
    SetWindowSubclass(handle, theme::combo_message, 1, 0);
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
    if (client.right == 0 || client.bottom == 0) {
        return;
    }
    WorkspacePositions positions;
    regions_ = workspace_layout(client, layout_preferences_, focus_viewport_);
    const auto &view = regions_.viewport;
    positions.place(window_.viewport(), view.left, view.top, view.right - view.left, view.bottom - view.top);
    positions.place(scene_tabs_.handle(), WorkspaceLayout::gap, toolbar_height,
                    client.right - 2 * WorkspaceLayout::gap, WorkspaceLayout::scene_tabs_height);
    positions.place(button_handle(Action::ToggleOutputLog), 8, client.bottom - status_height + 2, 96, 23);
    const auto top_button = [&](Action action, int x, int width) {
        positions.place(button_handle(action), x, 10, width, 31);
    };
    top_button(Action::Open, 148, 56);
    top_button(Action::Save, 208, 54);
    top_button(Action::Undo, 272, 55);
    top_button(Action::Redo, 329, 55);
    top_button(Action::AddMenu, 394, 66);
    top_button(Action::ProjectScenes, 465, 70);
    top_button(Action::ShowAssets, client.right - 332, 77);
    top_button(Action::LayoutMenu, client.right - 250, 62);
    top_button(Action::ToggleViewportFocus, client.right - 184, 87);
    top_button(Action::EditorSettings, client.right - 93, 83);

    const int view_y = regions_.view_header.top + 6;
    positions.place(button_handle(Action::ViewModeMenu), view.left + 8, view_y, 170, 28);
    positions.place(button_handle(Action::SelectTool), view.left + 190, view_y, 56, 28);
    positions.place(button_handle(Action::MoveTool), view.left + 249, view_y, 56, 28);
    positions.place(button_handle(Action::FrameSelection), view.left + 309, view_y, 62, 28);
    positions.place(button_handle(Action::Capture), view.right - 96, regions_.view_footer.top + 4, 88, 23);

    if (!IsRectEmpty(&regions_.outliner)) {
        layout_outliner(positions, regions_.outliner);
    }
    if (!IsRectEmpty(&regions_.details)) {
        layout_details(positions, regions_.details);
    }
    if (!IsRectEmpty(&regions_.assets)) {
        layout_assets(positions, regions_.assets);
    }
    if (!IsRectEmpty(&regions_.output_log)) {
        const auto &drawer = regions_.output_log;
        positions.place(output_log_.handle(), drawer.left, drawer.top, drawer.right - drawer.left, drawer.bottom - drawer.top);
    }
    positions.apply();
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::layout_outliner(WorkspacePositions &positions, RECT pane) {
    const int width = pane.right - pane.left;
    positions.place(outliner_search_, pane.left + 10, pane.top + 39, width - 20, 26);
    positions.place(outliner_, pane.left + 4, pane.top + 72, width - 8, pane.bottom - pane.top - 118);
    const int action_width = (width - 26) / 2;
    positions.place(button_handle(Action::ChooseParent), pane.left + 10, pane.bottom - 37, action_width, 28);
    positions.place(button_handle(Action::DeleteObject), pane.left + 16 + action_width, pane.bottom - 37, action_width, 28);
}

void Workspace::layout_assets(WorkspacePositions &positions, RECT pane) {
    positions.place(asset_search_, pane.left + 104, pane.top + 9, pane.right - pane.left - 302, 26);
    positions.place(button_handle(Action::ImportAsset), pane.right - 191, pane.top + 9, 53, 26);
    positions.place(button_handle(Action::PlaceAsset), pane.right - 133, pane.top + 9, 50, 26);
    positions.place(button_handle(Action::ReimportAsset), pane.right - 78, pane.top + 9, 68, 26);
    positions.place(asset_list_, pane.left + 7, pane.top + 45, pane.right - pane.left - 14, pane.bottom - pane.top - 51);
}

void Workspace::layout_details(WorkspacePositions &positions, RECT pane) {
    const int side = pane.left + pane_padding;
    const int side_content_width = pane.right - side - pane_padding;
    const int axis_width = (side_content_width - 12) / 3;
    const int axis_pitch = axis_width + 6;
    const int pair_width = (side_content_width - 8) / 2;
    positions.place(button_handle(Action::Inspector), side, top + 6, pair_width, 28);
    positions.place(button_handle(Action::Settings), side + pair_width + 8, top + 6, pair_width, 28);
    positions.place(fields_[0], side, top + 92, side_content_width, 29);
    for (int axis = 0; axis < 3; ++axis) {
        positions.place(fields_[1 + axis], side + axis * axis_pitch, top + (selection_ == light_selection ? 126 : 176), axis_width, 29);
        positions.place(fields_[4 + axis], side + axis * axis_pitch, top + 256, axis_width, 29);
    }
    if (panel_ != Panel::Material) {
        positions.place(button_handle(Action::OpenColor), side, top + 321, side_content_width, 32);
    }
    const auto pair = [&](Field a, Field b, int y) {
        positions.place(fields_[static_cast<unsigned>(a)], side, y, pair_width, 29);
        positions.place(fields_[static_cast<unsigned>(b)], side + pair_width + 8, y, pair_width, 29);
    };
    if (panel_ != Panel::Material) {
        pair(Field::Roughness, Field::Metallic, top + 381);
    }
    positions.place(button_handle(Action::EditMaterial), side, top + 417, side_content_width, 28);
    positions.place(button_handle(Action::MaterialSurface), side, top + 101, axis_width, 27);
    positions.place(button_handle(Action::MaterialOptics), side + axis_pitch, top + 101, axis_width, 27);
    positions.place(button_handle(Action::MaterialTextures), side + 2 * axis_pitch, top + 101, axis_width, 27);
    positions.place(button_handle(Action::ResetMaterial), side, pane.bottom - 30, side_content_width, 26);
    if (panel_ == Panel::Material) {
        positions.place(button_handle(Action::OpenColor), side, top + 139, side_content_width, 29);
        for (const auto &row : material_pairs) {
            pair(row.left, row.right, top + row.y);
        }
        for (int axis = 0; axis < 3; ++axis) {
            positions.place(fields_[static_cast<unsigned>(emission_fields[axis])], side + axis * axis_pitch,
                            top + 381, axis_width, 29);
        }
        positions.place(button_handle(Action::ToggleMaterialSidedness), side, top + 419, side_content_width, 27);
        positions.place(optical_choice_, side, top + 141, side_content_width, 245);
        positions.place(texture_group_, side, top + 140, side_content_width, 145);
        positions.place(button_handle(Action::ToggleOpticalValue), side, top + 213, side_content_width, 30);
        const bool color = std::holds_alternative<DirectX::XMFLOAT3>(optical_values_[optical_property_]);
        for (unsigned channel = 0; channel < 3; ++channel) {
            positions.place(fields_[optical_field + channel], side + static_cast<int>(channel) * axis_pitch,
                            top + 214, color ? axis_width : side_content_width, 29);
        }
        for (unsigned slot = 0; slot < material_texture_buttons.size(); ++slot) {
            positions.place(button_handle(material_texture_buttons[slot]), side, top + 199 + 51 * slot,
                            side_content_width, 28);
        }
    }
    const auto color_start = light_color_top(selection_);
    for (int axis = 0; axis < 3; ++axis) {
        positions.place(fields_[static_cast<unsigned>(light_color_fields[axis])], side + axis * axis_pitch, color_start + 39, axis_width, 29);
        positions.place(fields_[static_cast<unsigned>(light_direction_fields[axis])], side + axis * axis_pitch, top + 381, axis_width, 29);
    }
    pair(Field::LightIntensity, Field::LightRange, color_start + 93);
    pair(Field::SpotInner, Field::SpotOuter, top + 434);
    const bool spotlight = selection_ >= 0 && object_shapes_[selection_] == scene::Shape::SpotLight;
    positions.place(button_handle(Action::ToggleLightShadows), side, top + (spotlight ? 466 : 345), side_content_width, 25);
    positions.place(button_handle(Action::UseCamera), side, pane.bottom - 30, side_content_width, 26);

    positions.place(settings_category_, side, top + 116, side_content_width, 202);
    const int tab_width = (side_content_width - 8) / 2;
    positions.place(indirect_effects_, side, top + 153, tab_width, 28);
    positions.place(indirect_probes_, side + tab_width + 8, top + 153, tab_width, 28);
    positions.place(button_handle(Action::ToggleDiffuseProbes), side, top + 191, side_content_width, 32);
    positions.place(technique_choice_, side, shadow_technique_y, side_content_width, 160);
    positions.place(button_handle(Action::ToggleOcclusion), side, ao_toggle_y, side_content_width, 32);
    positions.place(button_handle(Action::ToggleRayOcclusion), side, ray_ao_toggle_y, side_content_width, 32);
    positions.place(button_handle(Action::ToggleReflections), side, reflection_toggle_y, side_content_width, 32);
    positions.place(button_handle(Action::ToggleHybridReflections), side, hybrid_reflection_y, side_content_width, 32);
    for (unsigned index = 0; index < render_fields_.size(); ++index) {
        positions.place(render_fields_[index], side + side_content_width - setting_value_width, render_settings[index].y,
              setting_value_width, 29);
    }
    positions.place(exposure_field_, side + side_content_width - setting_value_width, exposure_y, setting_value_width, 29);
    positions.place(button_handle(Action::ToggleTemporalAntialiasing), side, temporal_antialiasing_y, side_content_width, 32);
    positions.place(button_handle(Action::ChooseEnvironment), side, top + 391, 164, 30);
    positions.place(button_handle(Action::ClearEnvironment), side + 172, top + 391, 80, 30);
    positions.place(button_handle(Action::ToggleGpuCulling), side, top + 169, side_content_width, 32);
    positions.place(button_handle(Action::ResetSettings), side, pane.bottom - 30, side_content_width, 26);
}

std::optional<LRESULT> Workspace::message(UINT type, WPARAM wparam, LPARAM lparam) {
    switch (type) {
        case WM_CLOSE:
            events_.push_back({Action::Close});
            return 0;
        case WM_SIZE:
            layout();
            return std::nullopt;
        case WM_SETCURSOR: {
            POINT point{};
            GetCursorPos(&point);
            ScreenToClient(window_.handle(), &point);
            if (const auto splitter = splitter_at(point); splitter != Splitter::None) {
                SetCursor(LoadCursorW(nullptr, splitter == Splitter::Drawer ? IDC_SIZENS : IDC_SIZEWE));
                return TRUE;
            }
            return std::nullopt;
        }
        case WM_LBUTTONDOWN: {
            const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            dragging_ = splitter_at(point);
            if (dragging_ != Splitter::None) {
                drag_origin_ = point;
                SetCapture(window_.handle());
                update_splitter(point);
                return 0;
            }
            return std::nullopt;
        }
        case WM_MOUSEMOVE:
            if (dragging_ != Splitter::None) {
                update_splitter({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
                return 0;
            }
            return std::nullopt;
        case WM_LBUTTONUP:
            if (dragging_ != Splitter::None) {
                const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                update_splitter(point);
                dragging_ = Splitter::None;
                ReleaseCapture();
                InvalidateRect(window_.handle(), &drag_guide_, FALSE);
                if (point.x != drag_origin_.x || point.y != drag_origin_.y) {
                    apply_layout(drag_preferences_);
                }
                return 0;
            }
            return std::nullopt;
        case WM_CAPTURECHANGED:
            dragging_ = Splitter::None;
            InvalidateRect(window_.handle(), &drag_guide_, FALSE);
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
                if (row >= 0 && static_cast<std::size_t>(row) < object_rows_.size()) {
                    events_.push_back({Action::SelectObject, objects_[object_rows_[row]].object});
                }
            } else if (command == outliner_id && notice == LBN_DBLCLK) {
                events_.push_back({Action::FrameSelection});
            } else if (command == outliner_search_id && notice == EN_CHANGE) {
                refresh_outliner(false);
                InvalidateRect(window_.handle(), &regions_.outliner, FALSE);
            } else if (command == asset_search_id && notice == EN_CHANGE) {
                refresh_assets(selected_asset(), false);
                InvalidateRect(window_.handle(), &regions_.assets, FALSE);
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
            } else if (command == technique_id && notice == CBN_SELCHANGE) {
                const auto combo_handle = reinterpret_cast<HWND>(lparam);
                const auto row = static_cast<int>(SendMessageW(combo_handle, CB_GETCURSEL, 0, 0));
                if (row >= 0) {
                    events_.push_back({Action::SetTechnique, row});
                }
            } else if (command == optical_choice_id && notice == CBN_SELCHANGE) {
                const auto row = SendMessageW(optical_choice_, CB_GETCURSEL, 0, 0);
                if (row >= 0 && static_cast<std::size_t>(row) < optical_values_.size()) {
                    optical_property_ = static_cast<unsigned>(row);
                    refresh_optical_fields();
                    sync_panels();
                    layout();
                }
            } else if (command == texture_group_id && notice == CBN_SELCHANGE) {
                const auto row = SendMessageW(texture_group_, CB_GETCURSEL, 0, 0);
                if (row >= 0 && static_cast<std::size_t>(row) < texture_groups.size()) {
                    material_texture_group_ = static_cast<unsigned>(row);
                    refresh_material_textures();
                    sync_panels();
                    InvalidateRect(window_.handle(), &regions_.details, FALSE);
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
            } else if (const auto field = std::ranges::find(fields_, reinterpret_cast<HWND>(lparam)); field != fields_.end()) {
                if (notice == EN_KILLFOCUS) {
                    const auto index = static_cast<unsigned>(field - fields_.begin());
                    const auto property = index >= optical_field ? first_optical_property + optical_property_ : 0;
                    events_.push_back({Action::CommitField, static_cast<int>(index), control_text(*field), property});
                }
            } else if (notice <= 1) {
                const HWND focused = GetFocus();
                if (notice == 1 && command == number(Action::Undo) &&
                    (focused == outliner_search_ || focused == asset_search_ || focused == output_log_.search_handle())) {
                    SendMessageW(focused, EM_UNDO, 0, 0);
                    return 0;
                }
                if (notice == 1 && (focused == exposure_field_ ||
                                    std::ranges::find(fields_, focused) != fields_.end() ||
                                    std::ranges::find(render_fields_, focused) != render_fields_.end())) {
                    if (command == number(Action::Undo)) {
                        SendMessageW(focused, EM_UNDO, 0, 0);
                        return 0;
                    }
                    SetFocus(window_.viewport());
                }
                const auto action = static_cast<Action>(command);
                const auto slot = std::ranges::find(material_texture_buttons, action);
                if (slot != material_texture_buttons.end()) {
                    const auto &group = texture_groups[material_texture_group_];
                    const auto row = static_cast<unsigned>(slot - material_texture_buttons.begin());
                    if (row < group.count) {
                        events_.push_back({action, static_cast<int>(first_texture_property + group.first + row)});
                    }
                } else if (action == Action::ToggleOpticalValue) {
                    events_.push_back({action, static_cast<int>(first_optical_property + optical_property_)});
                } else {
                    events_.push_back({action});
                }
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
    fill(dc, client, theme::canvas);
    fill(dc, {0, 0, client.right, toolbar_height - 5}, frame_color);
    rounded(dc, {14, 12, 39, 37}, theme::field, 10);
    label(dc, heading_, {14, 11, 39, 37}, L"T", accent, DT_CENTER);
    label(dc, title_, {47, 0, 143, toolbar_height - 4}, L"TajsEngine", text);
    label(dc, body_, {548, 0, client.right - 344, toolbar_height - 4}, project_name_, muted, DT_CENTER);

    for (const auto &pane : {regions_.outliner, regions_.details, regions_.assets}) {
        if (!IsRectEmpty(&pane)) {
            rounded(dc, pane, panel);
        }
    }
    const auto &tree = regions_.outliner;
    if (!IsRectEmpty(&tree)) {
        label(dc, heading_, {tree.left + 12, top, tree.right - 86, top + 37}, L"Outliner", text);
        const auto total = std::to_wstring(objects_.size());
        const auto count = object_rows_.size() == objects_.size() ? total + L" objects" :
                           std::to_wstring(object_rows_.size()) + L" / " + total;
        label(dc, body_, {tree.right - 86, top, tree.right - 12, top + 37}, count, muted, DT_RIGHT);
        if (object_rows_.empty()) {
            label(dc, body_, {tree.left + 12, top + 78, tree.right - 10, top + 106}, L"No matching objects", muted);
        }
    }
    const auto &assets = regions_.assets;
    if (!IsRectEmpty(&assets)) {
        label(dc, heading_, {assets.left + 12, assets.top, assets.left + 102, assets.top + 44}, L"Content", text);
        fill(dc, {assets.left + 8, assets.top + 41, assets.right - 8, assets.top + 42}, line);
        if (asset_rows_.empty()) {
            label(dc, body_, {assets.left + 13, assets.top + 48, assets.right - 12, assets.top + 82},
                  assets_.empty() ? L"Import a glTF mesh to add it to this project." : L"No matching assets", muted);
        }
    }

    rounded(dc, regions_.view_header, frame_color);
    rounded(dc, regions_.view_footer, frame_color);
    const auto &view = regions_.viewport;
    fill(dc, {view.left, view.top - 1, view.right, view.top}, line);
    const bool wide_view = view.right - view.left >= 620;
    if (wide_view) {
        label(dc, body_, {view.left + 379, top, view.right - 12, view.top}, timing_label_, theme::live, DT_RIGHT);
    }
    const int footer_end = regions_.view_footer.bottom;
    const int context_end = wide_view || timing_compact_.empty() ? view.right - 12 : view.right - 129;
    const auto &active_view = view_info(frame_.output);
    label(dc, body_, {view.left + 12, view.bottom + 3, view.right - 105, view.bottom + 29},
          wide_view ? active_view.legend : active_view.summary, text);
    const auto context = producer_status_.empty() ? producer_label_ : producer_status_ + L"  /  " + producer_label_;
    label(dc, body_, {view.left + 12, view.bottom + 28, context_end, footer_end - 3}, context,
          producer_status_.empty() ? muted : theme::warning);
    if (!wide_view) {
        label(dc, body_, {view.right - 128, view.bottom + 28, view.right - 12, footer_end - 3},
              timing_compact_, theme::live, DT_RIGHT);
    }
    if (!IsRectEmpty(&regions_.details)) {
        paint_details(dc);
    }
    for (const auto &splitter : {regions_.outliner_splitter, regions_.details_splitter}) {
        if (!IsRectEmpty(&splitter)) {
            const int x = (splitter.left + splitter.right) / 2;
            const int y = (splitter.top + splitter.bottom) / 2;
            rounded(dc, {x - 1, y - 13, x + 2, y + 13}, line, 4);
        }
    }
    const auto &drawer_splitter = regions_.drawer_splitter;
    if (!IsRectEmpty(&drawer_splitter)) {
        const int x = (drawer_splitter.left + drawer_splitter.right) / 2;
        const int y = (drawer_splitter.top + drawer_splitter.bottom) / 2;
        rounded(dc, {x - 14, y - 1, x + 14, y + 2}, line, 4);
    }
    const auto hint = frame_.output == Output::ShadowMap ? L"Light-space view. Select objects in the Outliner." :
                      move_tool_ ? L"Drag to move on XZ" : L"F to frame selection";
    const auto info = status_.empty() ? std::wstring_view(hint) : std::wstring_view(status_);
    label(dc, body_, {113, client.bottom - status_height, client.right / 2 + 55, client.bottom}, info, muted);
    label(dc, body_, {client.right / 2 + 60, client.bottom - status_height, client.right - 14, client.bottom},
          L"Right-drag to look  /  F7 views  /  F11 focus", muted, DT_RIGHT);
    if (dragging_ != Splitter::None) {
        fill(dc, drag_guide_, theme::accent);
    }
}

void Workspace::paint_details(HDC dc) const {
    const int side = regions_.details.left + pane_padding;
    const int end = regions_.details.right - pane_padding;
    const int axis_width = (end - side - 12) / 3;
    const int axis_pitch = axis_width + 6;
    const int second = side + (end - side - 8) / 2 + 8;
    fill(dc, {side, top + bar, end, top + bar + 1}, line);
    if (panel_ == Panel::SceneSettings) {
        paint_settings(dc, side);
    } else if (panel_ == Panel::Material) {
        paint_material(dc, side, end);
    } else if (selection_ == no_selection) {
        label(dc, heading_, {side, top + 52, end, top + 76}, L"No selection", text);
        label(dc, body_, {side, top + 79, end, top + 103}, frame_.output == Output::ShadowMap ?
              L"Select an object in the Outliner." : L"Select in the viewport or Outliner.", muted);
    } else {
        label(dc, heading_, {side, top + 52, end, top + 80}, object_kind_, accent);
        const int position_y = top + (selection_ == light_selection ? 81 : 131);
        label(dc, heading_, {side, position_y, end, position_y + 25},
              selection_ == light_selection ? L"Direction toward the light" : local_position_ ? L"Local position" : L"Position", text);
        const bool local_light = selection_ >= 0 && scene::is_local_light(object_shapes_[selection_]);
        if (selection_ == light_selection || local_light) {
            const int color_start = light_color_top(selection_);
            label(dc, heading_, {side, color_start, end, color_start + 24}, L"Light color (linear)", text);
            for (int axis = 0; axis < 3; ++axis) {
                label(dc, body_, {side + axis * axis_pitch, color_start + 21, side + axis * axis_pitch + axis_width, color_start + 40},
                      std::wstring_view(L"RGB" + axis, 1), muted);
            }
            label(dc, body_, {side, color_start + 72, second - 8, color_start + 94},
                  local_light ? L"Intensity (cd)" : L"Illuminance (lx)", muted);
            if (local_light) {
                label(dc, body_, {second, color_start + 72, end, color_start + 94}, L"Range", muted);
            }
            if (local_light && object_shapes_[selection_] == scene::Shape::SpotLight) {
                label(dc, heading_, {side, top + 340, end, top + 365}, L"Spot direction", text);
                for (int axis = 0; axis < 3; ++axis) {
                    label(dc, body_, {side + axis * axis_pitch, top + 360, side + axis * axis_pitch + axis_width, top + 381},
                          std::wstring_view(L"XYZ" + axis, 1), muted);
                }
                label(dc, body_, {side, top + 414, second - 8, top + 434}, L"Inner (\u00B0)", muted);
                label(dc, body_, {second, top + 414, end, top + 434}, L"Outer (\u00B0)", muted);
            }
        } else if (scene::has_geometry(object_shapes_[selection_])) {
            const auto shape = object_shapes_[selection_];
            const bool column = shape == scene::Shape::Column;
            const bool mesh = shape == scene::Shape::Mesh;
            label(dc, heading_, {side, top + 213, end, top + 236},
                  mesh ? L"Scale" : L"Dimensions", text);
            label(dc, heading_, {side, top + 293, end, top + 317}, L"Material", text);
            label(dc, body_, {side, top + 359, second - 8, top + 380}, L"Roughness", muted);
            label(dc, body_, {second, top + 359, end, top + 380}, L"Metallic", muted);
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
}

void Workspace::paint_material(HDC dc, int side, int end) const {
    label(dc, heading_, {side, top + 47, end, top + 72}, L"Material", accent);
    label(dc, body_, {side, top + 73, end, top + 94}, material_name_, muted);
    const auto property_label = [&](MaterialProperty property, RECT area) {
        const auto index = static_cast<unsigned>(property);
        label(dc, body_, area, material_labels[index], material_overrides_[index] ? accent : muted);
    };
    if (material_page_ == MaterialPage::Textures) {
        const auto &group = texture_groups[material_texture_group_];
        for (unsigned slot = 0; slot < group.count; ++slot) {
            const int y = top + 179 + 51 * slot;
            property_label(static_cast<MaterialProperty>(first_texture_property + group.first + slot), {side, y, end, y + 20});
        }
        return;
    }
    if (material_page_ == MaterialPage::Optics) {
        const auto property = static_cast<MaterialProperty>(first_optical_property + optical_property_);
        if (std::holds_alternative<DirectX::XMFLOAT3>(optical_values_[optical_property_])) {
            const int axis_width = (end - side - 12) / 3;
            for (int axis = 0; axis < 3; ++axis) {
                const int x = side + axis * (axis_width + 6);
                label(dc, body_, {x, top + 193, x + axis_width, top + 214}, std::wstring_view(L"RGB" + axis, 1), muted);
            }
        } else if (property != MaterialProperty::Unlit) {
            property_label(property, {side, top + 190, end, top + 211});
        }
        const wchar_t *hint = nullptr;
        switch (property) {
            case MaterialProperty::AttenuationDistance: hint = L"0 m means infinite distance."; break;
            case MaterialProperty::IndexOfRefraction: hint = L"0 selects legacy specular compatibility."; break;
            case MaterialProperty::Transmission: hint = L"Path Reference traces scene refraction."; break;
            case MaterialProperty::Thickness: hint = L"Positive thickness selects a closed volume."; break;
            case MaterialProperty::Dispersion: hint = L"Path Reference evaluates dispersion."; break;
            default: break;
        }
        if (hint) {
            label(dc, body_, {side, top + 253, end, top + 277}, hint, muted);
        }
        return;
    }
    const int second = side + (end - side - 8) / 2 + 8;
    for (const auto &row : material_pairs) {
        const int y = top + row.y - 21;
        property_label(row.left_property, {side, y, second - 8, y + 21});
        property_label(row.right_property, {second, y, end, y + 21});
    }
    label(dc, heading_, {side, top + 340, end, top + 361}, L"Emission (cd/m\u00B2)",
          material_overrides_[static_cast<unsigned>(MaterialProperty::Emission)] ? accent : text);
    const int axis_width = (end - side - 12) / 3;
    for (int axis = 0; axis < 3; ++axis) {
        const int x = side + axis * (axis_width + 6);
        label(dc, body_, {x, top + 361, x + axis_width, top + 381}, std::wstring_view(L"RGB" + axis, 1), muted);
    }
}

void Workspace::paint_settings(HDC dc, int side) const {
    const int end = regions_.details.right - pane_padding;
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
        fill(dc, item.rcItem, panel);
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
        if (item.itemState & ODS_SELECTED) {
            rounded(dc, {rect.left + 3, rect.top + 1, rect.right - 3, rect.bottom - 1}, control_fill, 8);
            fill(dc, {rect.left + 3, rect.top + 7, rect.left + 5, rect.bottom - 7}, accent);
        }
        std::wstring_view glyph = item.CtlID == asset_list_id ? L"\u25c7" : L"\u2600";
        int indent = 0;
        int end = rect.right - 5;
        bool hidden = false;
        if (item.CtlID == outliner_id && item.itemID < object_rows_.size()) {
            const auto &entry = objects_[object_rows_[item.itemID]];
            if (entry.object >= 0) {
                glyph = shape_glyphs[static_cast<unsigned>(object_shapes_[entry.object])];
            }
            const int max_indent = std::max(0L, rect.right - rect.left - 132);
            indent = std::min(max_indent, static_cast<int>(std::min(entry.depth, 12U)) * 11);
            hidden = entry.hidden;
            end -= visibility_width;
            visibility_icon(dc, rect, hidden);
        }
        label(dc, body_, {rect.left + 10 + indent, rect.top, rect.left + 30 + indent, rect.bottom}, glyph,
              (item.itemState & ODS_SELECTED) ? accent : muted);
        label(dc, body_, {rect.left + 32 + indent, rect.top, end, rect.bottom}, value, hidden ? muted : text);
    } else if (item.CtlType == ODT_COMBOBOX) {
        const auto rect = item.rcItem;
        fill(dc, rect, item.itemState & ODS_SELECTED ? selected_fill : control_fill);
        if (item.itemID != static_cast<UINT>(-1)) {
            const auto length = SendMessageW(item.hwndItem, CB_GETLBTEXTLEN, item.itemID, 0);
            if (length > 0) {
                std::wstring caption(static_cast<std::size_t>(length) + 1, L'\0');
                const auto copied = SendMessageW(item.hwndItem, CB_GETLBTEXT, item.itemID,
                                                reinterpret_cast<LPARAM>(caption.data()));
                if (copied > 0) {
                    caption.resize(static_cast<std::size_t>(copied));
                    label(dc, body_, {rect.left + 8, rect.top, rect.right - 5, rect.bottom}, caption,
                          item.itemState & ODS_DISABLED ? muted : text);
                }
            }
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
            std::pair{Action::ToggleGpuCulling, frame_.gpu_frustum_culling},
            std::pair{Action::ToggleMaterialSidedness, material_double_sided_},
            std::pair{Action::ToggleOpticalValue, std::get_if<bool>(&optical_values_[optical_property_]) &&
                                                std::get<bool>(optical_values_[optical_property_])}
        };
        const auto toggle = std::ranges::find(toggles, action, &std::pair<Action, bool>::first);
        const bool active = action == (move_tool_ ? Action::MoveTool : Action::SelectTool) ||
                            (action == Action::ShowAssets && layout_preferences_.assets_visible && !focus_viewport_) ||
                            (action == Action::ToggleOutputLog && layout_preferences_.output_log_visible && !focus_viewport_) ||
                            (action == Action::ToggleViewportFocus && focus_viewport_) ||
                            (action == Action::Inspector && panel_ == Panel::Inspector) ||
                            (action == Action::Settings && panel_ == Panel::SceneSettings) ||
                            (action == Action::MaterialSurface && material_page_ == MaterialPage::Surface) ||
                            (action == Action::MaterialOptics && material_page_ == MaterialPage::Optics) ||
                            (action == Action::MaterialTextures && material_page_ == MaterialPage::Textures) ||
                            item.CtlID == (probe_settings_ ? indirect_probes_id : indirect_effects_id);
        const bool enabled = !(item.itemState & ODS_DISABLED);
        const auto rect = item.rcItem;
        POINT origin{};
        MapWindowPoints(item.hwndItem, window_.handle(), &origin, 1);
        const bool on_panel = PtInRect(&regions_.outliner, origin) || PtInRect(&regions_.details, origin) ||
                              PtInRect(&regions_.assets, origin);
        fill(dc, rect, action == Action::ToggleOutputLog ? theme::canvas : on_panel ? panel : frame_color);
        const auto background = active ? accent : (item.itemState & ODS_SELECTED) ? selected_fill :
                                enabled ? control_fill : on_panel ? panel : frame_color;
        rounded(dc, rect, background);
        if (action == Action::OpenColor) {
            fill(dc, {rect.left + 9, rect.top + 7, rect.left + 39, rect.bottom - 7}, color_);
        }
        wchar_t caption[256]{};
        const auto length = GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));
        const std::wstring_view value(caption, static_cast<std::size_t>(length));
        const bool texture_slot = action >= Action::MaterialBaseColorTexture && action <= Action::MaterialEmissiveTexture;
        if (action == Action::ViewModeMenu || texture_slot) {
            label(dc, heading_, {rect.left + 10, rect.top, rect.right - 24, rect.bottom}, value,
                  texture_slot ? (enabled ? text : muted) : accent);
            const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
            SetDCPenColor(dc, enabled ? accent : muted);
            const int x = rect.right - 13;
            const int y = (rect.top + rect.bottom) / 2;
            const POINT caret[]{{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
            Polyline(dc, caret, 3);
            SelectObject(dc, pen);
        } else if (toggle != toggles.end()) {
            label(dc, body_, {rect.left + 10, rect.top, rect.right - 51, rect.bottom}, value, text);
            label(dc, heading_, {rect.right - 45, rect.top, rect.right - 10, rect.bottom},
                  toggle->second ? L"On" : L"Off", toggle->second ? accent : muted, DT_RIGHT);
        } else {
            label(dc, heading_, rect, value, active ? theme::canvas : enabled ? text : muted, DT_CENTER);
        }
    }
    if (item.itemState & ODS_FOCUS) {
        RECT focus = item.rcItem;
        InflateRect(&focus, -3, -3);
        fill(dc, {focus.left, focus.bottom - 1, focus.right, focus.bottom}, accent);
    }
}

std::vector<Event> Workspace::take_events() {
    return std::exchange(events_, {});
}

void Workspace::set_scene(const scene::SceneDocument &document, std::span<const std::uint8_t> hidden, bool sun_hidden) {
    object_shapes_.clear();
    object_shapes_.reserve(document.objects.size());
    for (const auto &object : document.objects) {
        object_shapes_.push_back(object.shape);
    }
    objects_.clear();
    objects_.reserve(document.objects.size() + 1);
    objects_.push_back({light_selection, 0, L"Directional light", sun_hidden});
    for (const auto &entry : scene_outliner(document)) {
        const auto &object = document.objects[entry.object];
        auto title = object.name.empty() ? std::wstring(shape_labels[static_cast<unsigned>(object.shape)]) + L" " +
                                           std::to_wstring(entry.object + 1) : wide(object.name);
        objects_.push_back({static_cast<int>(entry.object), entry.depth, std::move(title),
                            !hidden.empty() && hidden[entry.object] != 0});
    }
    refresh_outliner(true);
}

void Workspace::refresh_outliner(bool preserve_scroll) {
    const auto query = control_text(outliner_search_);
    const auto scroll = preserve_scroll ? SendMessageW(outliner_, LB_GETTOPINDEX, 0, 0) : 0;
    const bool visible = IsWindowVisible(outliner_);
    if (visible) {
        SendMessageW(outliner_, WM_SETREDRAW, FALSE, 0);
    }
    SendMessageW(outliner_, LB_RESETCONTENT, 0, 0);
    object_rows_.clear();
    for (std::size_t index = 0; index < objects_.size(); ++index) {
        const auto &object = objects_[index];
        if (contains(object.name, query)) {
            const auto row = SendMessageW(outliner_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(object.name.c_str()));
            if (row < 0) {
                break;
            }
            object_rows_.push_back(index);
        }
    }
    select_outliner_row();
    SendMessageW(outliner_, LB_SETTOPINDEX, scroll, 0);
    if (visible) {
        SendMessageW(outliner_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(outliner_, nullptr, FALSE);
    }
    ShowWindow(outliner_, !object_rows_.empty() && layout_preferences_.outliner_visible && !focus_viewport_ ? SW_SHOWNA : SW_HIDE);
}

void Workspace::select_outliner_row() {
    const auto row = std::ranges::find_if(object_rows_, [&](std::size_t index) {
        return objects_[index].object == selection_;
    });
    SendMessageW(outliner_, LB_SETCURSEL, row == object_rows_.end() ? -1 : row - object_rows_.begin(), 0);
}

void Workspace::set_field(Field id, const std::wstring &value, bool visible) {
    const auto field = fields_[static_cast<unsigned>(id)];
    if (GetFocus() != field) {
        SetWindowTextW(field, value.c_str());
    }
    field_visible_[static_cast<unsigned>(id)] = visible;
    ShowWindow(field, visible && !focus_viewport_ && layout_preferences_.details_visible && field_on_panel(id)
              ? SW_SHOWNOACTIVATE : SW_HIDE);
}

bool Workspace::field_on_panel(Field field) const {
    if (panel_ == Panel::Inspector) {
        return field < Field::Opacity;
    }
    if (panel_ != Panel::Material) {
        return false;
    }
    if (material_page_ == MaterialPage::Optics) {
        return field >= Field::OpticalX;
    }
    return material_page_ == MaterialPage::Surface &&
           (field == Field::Roughness || field == Field::Metallic || (field >= Field::Opacity && field < Field::OpticalX));
}

void Workspace::set_inspector(const scene::SceneDocument &document, int selection) {
    selection_ = selection;
    select_outliner_row();
    const auto *object = selection >= 0 ? &document.objects[selection] : nullptr;
    local_position_ = object && object->parent != 0;
    const auto position = object ? object->position : document.direction_to_light;
    const auto size = object ? object->size : DirectX::XMFLOAT3{};
    const bool local_light = object && scene::is_local_light(object->shape);
    const bool show_light = local_light || selection == light_selection;
    const bool spotlight = local_light && object->shape == scene::Shape::SpotLight;
    const bool surface = object && scene::has_geometry(object->shape);
    material_name_ = surface ? wide(object->name) : L"";
    material_surface_ = surface;
    material_mesh_ = surface && object->shape == scene::Shape::Mesh;
    material_double_sided_ = material_mesh_ && object->material.double_sided;
    if (!material_surface_ && panel_ == Panel::Material) {
        panel_ = Panel::Inspector;
    }
    if (!material_surface_) {
        material_page_ = MaterialPage::Surface;
    }
    for (unsigned index = 0; index < material_overrides_.size(); ++index) {
        material_overrides_[index] = surface && scene::material_overridden(*object, static_cast<MaterialProperty>(index));
    }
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
    set_field(Field::Opacity, surface ? display_number(object->material.opacity) : L"", surface);
    set_field(Field::AlphaCutoff, surface ? display_number(object->material.alpha_cutoff) : L"", surface);
    set_field(Field::NormalScale, surface ? display_number(object->material.normal_scale) : L"", surface);
    set_field(Field::OcclusionStrength, surface ? display_number(object->material.occlusion_strength) : L"", surface);
    const auto emission = surface ? object->material.emission : DirectX::XMFLOAT3{};
    set_field(Field::EmissionRed, display_number(emission.x), surface);
    set_field(Field::EmissionGreen, display_number(emission.y), surface);
    set_field(Field::EmissionBlue, display_number(emission.z), surface);
    color_ = surface ? swatch(object->material.base_color) : 0;
    for (unsigned index = 0; index < optical_values_.size(); ++index) {
        const auto property = static_cast<MaterialProperty>(first_optical_property + index);
        optical_values_[index] = surface ? scene::material_property_value(*object, property) : scene::MaterialValue{};
    }
    refresh_optical_fields();
    for (unsigned slot = 0; slot < material_texture_names_.size(); ++slot) {
        const auto property = static_cast<MaterialProperty>(first_texture_property + slot);
        const bool available = material_surface_ && scene::material_property_available(*object, property);
        std::wstring name = L"No compatible UVs";
        if (available) {
            const auto &source = scene::material_texture_source(*object, property);
            if (!source.empty()) {
                name = source.filename().wstring();
            } else {
                name = scene::material_texture(*object, property).image ? L"Inherited from glTF" : L"No texture";
            }
        }
        material_texture_names_[slot] = std::move(name);
        material_texture_available_[slot] = available;
    }
    refresh_material_textures();
    EnableWindow(button_handle(Action::ResetMaterial), std::ranges::any_of(material_overrides_, std::identity{}));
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
    EnableWindow(button_handle(Action::FrameSelection), object != nullptr);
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
        scene_tabs_.set_dirty(dirty);
    }
}

void Workspace::set_view(std::wstring scene_name, std::wstring project_name, bool dirty, bool move_tool, bool can_undo, bool can_redo,
                         FrameOptions frame, const EditorPreferences &preferences, const scene::SceneDocument &document) {
    const bool title_changed = scene_name_ != scene_name || dirty_ != dirty;
    scene_name_ = std::move(scene_name);
    dirty_ = dirty;
    project_name_ = std::move(project_name);
    move_tool_ = move_tool;
    if (frame_.output != frame.output) {
        producer_label_ = L"Preparing view";
        producer_status_.clear();
        timing_label_.clear();
        timing_compact_.clear();
    }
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
    SetWindowTextW(button_handle(Action::ViewModeMenu), outputs[static_cast<unsigned>(frame_.output)].name);
    SendMessageW(technique_choice_, CB_SETCURSEL, static_cast<unsigned>(frame_.technique), 0);
    refresh_settings();
    if (!gpu_timings_ && frame_.output != Output::PathReference) {
        timing_label_.clear();
        timing_compact_.clear();
    }
    for (const auto &item : buttons_) {
        InvalidateRect(item.handle, nullptr, FALSE);
    }
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::update_title() {
    window_.title(scene_name_ + (dirty_ ? L" * - TajsEngine" : L" - TajsEngine"));
}

void Workspace::invalidate_viewport_readouts() const {
    InvalidateRect(window_.handle(), &regions_.view_header, FALSE);
    InvalidateRect(window_.handle(), &regions_.view_footer, FALSE);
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
    std::wstring compact;
    if (plan.available() && plan.requested.output == Output::PathReference) {
        timing = std::format(L"{}/{} spp", path_samples, plan.requested.reference_samples);
        compact = timing;
    }
    if (plan.available() && gpu_timings_) {
        const double duration = std::accumulate(timings.milliseconds.begin(), timings.milliseconds.end(), 0.0);
        if (duration > 0.0) {
            if (!timing.empty()) {
                timing += L"  /  ";
            }
            timing += std::format(L"Last GPU frame {:.2f} ms", duration);
            if (compact.empty()) {
                compact = std::format(L"GPU {:.2f} ms", duration);
            }
        }
        if (fps > 0.0f && plan.requested.output != Output::PathReference) {
            if (!timing.empty()) {
                timing += L"  /  ";
            }
            timing += std::format(L"{:.0f} FPS", fps);
            if (compact.empty()) {
                compact = std::format(L"{:.0f} FPS", fps);
            }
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
            fallback = std::wstring(fallback_label(choice.fallback));
            break;
        }
    }
    if (timing_label_ != timing || timing_compact_ != compact || producer_label_ != producer || producer_status_ != fallback) {
        timing_label_ = std::move(timing);
        timing_compact_ = std::move(compact);
        producer_label_ = std::move(producer);
        producer_status_ = std::move(fallback);
        invalidate_viewport_readouts();
    }
}

void Workspace::show_view_picker() {
    view_picker_.show(window_.handle(), button_handle(Action::ViewModeMenu), body_, heading_, frame_.output,
        [this](Output output) {
            events_.push_back({Action::SetOutput, static_cast<int>(output)});
            SetFocus(window_.viewport());
        }, [this] { SetFocus(window_.viewport()); });
}

void Workspace::show_panel(Panel page) {
    if (panel_ == page || (page == Panel::Material && !material_surface_)) {
        return;
    }
    panel_ = page;
    auto preferences = layout_preferences_;
    preferences.scene_settings = page == Panel::SceneSettings;
    apply_layout(preferences);
}

void Workspace::show_material_page(MaterialPage page) {
    if (!material_surface_) {
        return;
    }
    material_page_ = page;
    sync_panels();
    for (const auto action : {Action::MaterialSurface, Action::MaterialOptics, Action::MaterialTextures}) {
        InvalidateRect(button_handle(action), nullptr, FALSE);
    }
    InvalidateRect(window_.handle(), &regions_.details, FALSE);
}

void Workspace::refresh_optical_fields() {
    const auto &value = optical_values_[optical_property_];
    const auto property = static_cast<MaterialProperty>(first_optical_property + optical_property_);
    const auto *color = std::get_if<DirectX::XMFLOAT3>(&value);
    const auto *factor = std::get_if<float>(&value);
    if (factor) {
        const auto number_text = optical_distance(property) ? scene::format_distance_meters(*factor, always_meters_)
                                                             : display_number(*factor);
        set_field(Field::OpticalX, number_text, material_surface_);
    } else {
        set_field(Field::OpticalX, color ? display_number(color->x) : L"", material_surface_ && color);
    }
    set_field(Field::OpticalY, color ? display_number(color->y) : L"", material_surface_ && color);
    set_field(Field::OpticalZ, color ? display_number(color->z) : L"", material_surface_ && color);
    InvalidateRect(button_handle(Action::ToggleOpticalValue), nullptr, FALSE);
}

void Workspace::refresh_material_textures() {
    const auto &group = texture_groups[material_texture_group_];
    for (unsigned row = 0; row < group.count; ++row) {
        const auto slot = group.first + row;
        const auto handle = button_handle(material_texture_buttons[row]);
        SetWindowTextW(handle, material_texture_names_[slot].c_str());
        EnableWindow(handle, material_texture_available_[slot]);
    }
}

Workspace::MaterialTextureAction Workspace::material_texture_menu(const scene::SceneObject &object,
                                                                 MaterialProperty property) {
    enum Item { choose = 1, clear, reset };
    const auto menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, choose, L"Choose image...");
    AppendMenuW(menu, MF_STRING | (scene::material_texture(object, property).image ? 0 : MF_GRAYED), clear, L"Clear texture");
    AppendMenuW(menu, MF_STRING | (scene::material_overridden(object, property) ? 0 : MF_GRAYED), reset, L"Restore inherited texture");
    const auto &group = texture_groups[material_texture_group_];
    const auto slot = static_cast<unsigned>(property) - first_texture_property - group.first;
    RECT anchor{};
    GetWindowRect(slot < group.count ? button_handle(material_texture_buttons[slot]) : texture_group_, &anchor);
    const auto item = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom,
                                     0, window_.handle(), nullptr);
    DestroyMenu(menu);
    switch (item) {
        case choose: return MaterialTextureAction::Choose;
        case clear: return MaterialTextureAction::Clear;
        case reset: return MaterialTextureAction::Reset;
        default: return MaterialTextureAction::None;
    }
}

std::optional<MaterialProperty> Workspace::material_reset_menu() {
    const auto menu = CreatePopupMenu();
    for (unsigned index = 0; index < material_overrides_.size(); ++index) {
        if (material_overrides_[index]) {
            AppendMenuW(menu, MF_STRING, index + 1, material_labels[index]);
        }
    }
    constexpr auto reset_all = static_cast<unsigned>(MaterialProperty::Count) + 1;
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, reset_all, L"Reset all overrides");
    RECT anchor{};
    GetWindowRect(button_handle(Action::ResetMaterial), &anchor);
    const auto item = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_BOTTOMALIGN, anchor.left, anchor.top,
                                     0, window_.handle(), nullptr);
    DestroyMenu(menu);
    return item > 0 ? std::optional{static_cast<MaterialProperty>(item - 1)} : std::nullopt;
}

void Workspace::sync_panels() {
    const bool details_visible = !focus_viewport_ && layout_preferences_.details_visible;
    const bool inspect = details_visible && panel_ == Panel::Inspector;
    const bool material = details_visible && panel_ == Panel::Material;
    const bool surface = material && material_page_ == MaterialPage::Surface;
    const bool optics = material && material_page_ == MaterialPage::Optics;
    const bool textures = material && material_page_ == MaterialPage::Textures;
    const auto details = button_handle(Action::Inspector);
    const auto details_caption = panel_ == Panel::Material ? L"\u2039 Details" : L"Details";
    if (control_text(details) != details_caption) {
        SetWindowTextW(details, details_caption);
    }
    ShowWindow(details, details_visible ? SW_SHOWNA : SW_HIDE);
    ShowWindow(button_handle(Action::Settings), details_visible ? SW_SHOWNA : SW_HIDE);
    for (unsigned index = 0; index < fields_.size(); ++index) {
        ShowWindow(fields_[index], details_visible && field_visible_[index] && field_on_panel(static_cast<Field>(index))
                   ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    ShowWindow(button_handle(Action::UseCamera), inspect ? SW_SHOWNOACTIVATE : SW_HIDE);
    const bool local_light = selection_ >= 0 && scene::is_local_light(object_shapes_[selection_]);
    ShowWindow(button_handle(Action::OpenColor), material_surface_ && (inspect || surface)
               ? SW_SHOWNOACTIVATE : SW_HIDE);
    ShowWindow(button_handle(Action::EditMaterial), inspect && material_surface_ ? SW_SHOWNOACTIVATE : SW_HIDE);
    for (const auto action : {Action::MaterialSurface, Action::MaterialOptics, Action::MaterialTextures, Action::ResetMaterial}) {
        ShowWindow(button_handle(action), material ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    ShowWindow(button_handle(Action::ToggleMaterialSidedness), surface && material_mesh_
               ? SW_SHOWNOACTIVATE : SW_HIDE);
    ShowWindow(optical_choice_, optics ? SW_SHOWNOACTIVATE : SW_HIDE);
    const bool optical_toggle = optics && std::holds_alternative<bool>(optical_values_[optical_property_]);
    ShowWindow(button_handle(Action::ToggleOpticalValue), optical_toggle ? SW_SHOWNOACTIVATE : SW_HIDE);
    ShowWindow(texture_group_, textures ? SW_SHOWNOACTIVATE : SW_HIDE);
    for (unsigned slot = 0; slot < material_texture_buttons.size(); ++slot) {
        ShowWindow(button_handle(material_texture_buttons[slot]),
                   textures && slot < texture_groups[material_texture_group_].count ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    ShowWindow(button_handle(Action::ToggleLightShadows), inspect && local_light ? SW_SHOWNOACTIVATE : SW_HIDE);
    const bool scene_visible = details_visible && panel_ == Panel::SceneSettings;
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
    const auto hierarchy = scene_outliner(document);
    const auto selected = std::ranges::find(hierarchy, index, &OutlinerEntry::object);
    if (selected == hierarchy.end()) {
        return;
    }
    const auto current_parent = document.objects[index].parent;
    const auto menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (current_parent == 0 ? MF_CHECKED : 0), 1, L"Scene root");
    const auto subtree_end = std::find_if(selected + 1, hierarchy.end(), [&](const auto &entry) {
        return entry.depth <= selected->depth;
    });
    for (auto entry = hierarchy.begin(); entry != hierarchy.end(); ++entry) {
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
    AppendMenuW(menu, MF_STRING, number(Action::Save), L"Save scene\tCtrl+S");
    AppendMenuW(menu, MF_STRING, number(Action::SaveAs), L"Save scene as...\tCtrl+Shift+S");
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

void Workspace::show_add_menu() {
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, number(Action::AddBox), L"Box");
    AppendMenuW(menu, MF_STRING, number(Action::AddColumn), L"Column");
    AppendMenuW(menu, MF_STRING, number(Action::AddGroup), L"Group");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, number(Action::AddPointLight), L"Point light");
    AppendMenuW(menu, MF_STRING, number(Action::AddSpotLight), L"Spotlight");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (assets_busy_ ? MF_GRAYED : 0), number(Action::ImportAsset), L"Import glTF mesh...");
    RECT anchor{};
    GetWindowRect(button_handle(Action::AddMenu), &anchor);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom,
                                       0, window_.handle(), nullptr);
    DestroyMenu(menu);
    if (chosen) {
        events_.push_back({static_cast<Action>(chosen)});
    }
}

void Workspace::set_project_scene_tabs(const scene::Project &project, const std::filesystem::path &active_scene) {
    scene_tabs_.update(project.scenes, active_scene, scene_name_, dirty_);
}

void Workspace::show_project_scenes(const scene::Project &project, const std::filesystem::path &active_scene, bool from_tabs) {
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
    const auto overflow = scene_tabs_.overflow_button();
    GetWindowRect(from_tabs && IsWindowVisible(overflow) ? overflow : button_handle(Action::ProjectScenes), &anchor);
    const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, anchor.left, anchor.bottom,
                                      0, window_.handle(), nullptr);
    DestroyMenu(menu);
    if (chosen != 0) {
        events_.push_back({Action::OpenProjectScene, static_cast<int>(chosen - 1)});
    }
}

void Workspace::set_assets(const scene::Project &project, scene::AssetId selected) {
    assets_.clear();
    assets_.reserve(project.assets.size());
    for (const auto &asset : project.assets) {
        assets_.push_back({asset.id, asset.source.filename().wstring()});
    }
    refresh_assets(selected, true);
}

void Workspace::refresh_assets(scene::AssetId selected, bool preserve_scroll) {
    const auto query = control_text(asset_search_);
    const auto scroll = preserve_scroll ? SendMessageW(asset_list_, LB_GETTOPINDEX, 0, 0) : 0;
    const bool visible = IsWindowVisible(asset_list_);
    if (visible) {
        SendMessageW(asset_list_, WM_SETREDRAW, FALSE, 0);
    }
    SendMessageW(asset_list_, LB_RESETCONTENT, 0, 0);
    asset_rows_.clear();
    for (std::size_t index = 0; index < assets_.size(); ++index) {
        const auto &asset = assets_[index];
        if (!contains(asset.name, query)) {
            continue;
        }
        const auto row = SendMessageW(asset_list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(asset.name.c_str()));
        if (row < 0) {
            break;
        }
        asset_rows_.push_back(index);
        if (asset.id == selected) {
            SendMessageW(asset_list_, LB_SETCURSEL, row, 0);
        }
    }
    SendMessageW(asset_list_, LB_SETTOPINDEX, scroll, 0);
    if (visible) {
        SendMessageW(asset_list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(asset_list_, nullptr, FALSE);
    }
    sync_asset_browser();
    InvalidateRect(window_.handle(), &regions_.assets, FALSE);
}

void Workspace::set_assets_busy(bool busy) {
    assets_busy_ = busy;
    sync_asset_browser();
}

scene::AssetId Workspace::selected_asset() const {
    const auto row = SendMessageW(asset_list_, LB_GETCURSEL, 0, 0);
    return row >= 0 && static_cast<std::size_t>(row) < asset_rows_.size() ? assets_[asset_rows_[row]].id : 0;
}

void Workspace::sync_asset_browser() {
    const bool assets_visible = !focus_viewport_ && layout_preferences_.assets_visible;
    const auto outliner = !focus_viewport_ && layout_preferences_.outliner_visible ? SW_SHOWNA : SW_HIDE;
    for (const auto action : {Action::ChooseParent, Action::DeleteObject}) {
        ShowWindow(button_handle(action), outliner);
    }
    for (const auto action : {Action::ImportAsset, Action::PlaceAsset, Action::ReimportAsset}) {
        ShowWindow(button_handle(action), assets_visible ? SW_SHOWNA : SW_HIDE);
        EnableWindow(button_handle(action), !assets_busy_ && (action == Action::ImportAsset || selected_asset() != 0));
    }
    ShowWindow(outliner_search_, outliner);
    ShowWindow(outliner_, object_rows_.empty() ? SW_HIDE : outliner);
    ShowWindow(asset_search_, assets_visible ? SW_SHOWNA : SW_HIDE);
    ShowWindow(asset_list_, assets_visible && !asset_rows_.empty() ? SW_SHOWNA : SW_HIDE);
    InvalidateRect(button_handle(Action::ShowAssets), nullptr, FALSE);
}

std::optional<DirectX::XMFLOAT3> Workspace::pick_color(DirectX::XMFLOAT3 current) {
    static COLORREF palette[16]{};
    CHOOSECOLORW choice{};
    choice.lStructSize = sizeof(choice);
    choice.hwndOwner = window_.handle();
    const auto original = swatch(current);
    choice.rgbResult = original;
    choice.lpCustColors = palette;
    choice.Flags = CC_RGBINIT | CC_FULLOPEN;
    if (!ChooseColorW(&choice) || choice.rgbResult == original) {
        return std::nullopt;
    }
    const auto channel = [](unsigned value) {
        const float srgb = static_cast<float>(value) / 255;
        return srgb <= 0.04045f ? srgb / 12.92f : std::pow((srgb + 0.055f) / 1.055f, 2.4f);
    };
    return DirectX::XMFLOAT3{channel(GetRValue(choice.rgbResult)), channel(GetGValue(choice.rgbResult)),
                            channel(GetBValue(choice.rgbResult))};
}

LRESULT CALLBACK Workspace::outliner_message(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                              UINT_PTR, DWORD_PTR context) {
    auto &self = *reinterpret_cast<Workspace *>(context);
    if (message == WM_KEYDOWN && wparam == 'H') {
        if (!(lparam & (1L << 30)) && self.selection_ != no_selection) {
            self.events_.push_back({Action::ToggleObjectVisibility, self.selection_});
        }
        return 0;
    }
    if (message == WM_CHAR && (wparam == L'h' || wparam == L'H')) {
        return 0;
    }
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK || message == WM_RBUTTONUP) {
        const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lparam);
        const auto row = LOWORD(hit);
        RECT rect{};
        if (!HIWORD(hit) && row < self.object_rows_.size() &&
            SendMessageW(list, LB_GETITEMRECT, row, reinterpret_cast<LPARAM>(&rect)) != LB_ERR && PtInRect(&rect, point)) {
            const auto &object = self.objects_[self.object_rows_[row]];
            if (message == WM_RBUTTONUP) {
                const int selection = object.object;
                const HMENU menu = CreatePopupMenu();
                if (selection >= 0) {
                    AppendMenuW(menu, MF_STRING, number(Action::FrameSelection), L"Frame selection\tF");
                }
                AppendMenuW(menu, MF_STRING, number(Action::ToggleObjectVisibility),
                            object.hidden ? L"Show in viewport\tH" : L"Hide in viewport\tH");
                AppendMenuW(menu, MF_STRING, number(Action::ShowAllObjects), L"Show all objects");
                if (selection >= 0) {
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, number(Action::ChooseParent), L"Set parent...");
                    AppendMenuW(menu, MF_STRING, number(Action::DeleteObject), L"Delete");
                }
                auto anchor = point;
                ClientToScreen(list, &anchor);
                const auto chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                                  anchor.x, anchor.y, 0, self.window_.handle(), nullptr);
                DestroyMenu(menu);
                if (chosen) {
                    const auto action = static_cast<Action>(chosen);
                    if (action != Action::ToggleObjectVisibility && action != Action::ShowAllObjects) {
                        self.events_.push_back({Action::SelectObject, selection});
                    }
                    self.events_.push_back({action, selection});
                }
                return 0;
            }
            if (point.x >= rect.right - visibility_width) {
                if (message == WM_LBUTTONDOWN) {
                    self.events_.push_back({Action::ToggleObjectVisibility, object.object});
                }
                return 0;
            }
        }
    }
    return DefSubclassProc(list, message, wparam, lparam);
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
