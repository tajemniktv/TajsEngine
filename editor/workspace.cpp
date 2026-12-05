#include "editor/workspace.h"

#include "editor/editor_icons.h"
#include "editor/editor_controls.h"
#include "editor/editor_shortcuts.h"
#include "editor/editor_theme.h"
#include "editor/property_widgets.h"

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
constexpr int bar = WorkspaceLayout::viewport_bar_height;
constexpr int status_height = WorkspaceLayout::status_height;
constexpr int pane_padding = 14;
constexpr int setting_value_width = 102;
constexpr unsigned technique_id = 452;
constexpr unsigned exposure_id = 453;
constexpr unsigned settings_category_id = 454;
constexpr unsigned indirect_effects_id = 457;
constexpr unsigned indirect_probes_id = 458;
constexpr unsigned asset_list_id = 459;
constexpr unsigned asset_grid_id = 464;
constexpr unsigned utilization_id = 465;
constexpr int viewport_output_width = 204;
constexpr int caption_controls_width = 126;
constexpr int asset_card_width = 134;
constexpr int asset_card_height = 91;
constexpr unsigned asset_search_id = 461;
constexpr unsigned render_field_base = 470;
constexpr unsigned field_base = 500;
constexpr unsigned dock_tab_base = 680;
constexpr UINT_PTR exposure_subclass = 100;
constexpr UINT_PTR render_subclass_base = 200;

constexpr int exposure_y = 203;
constexpr int shadow_technique_y = 228;
constexpr int ao_toggle_y = 191;
constexpr int ray_ao_toggle_y = 227;
constexpr int reflection_toggle_y = 349;
constexpr int hybrid_reflection_y = 389;
constexpr int temporal_antialiasing_y = 248;

struct RenderSetting {
    const wchar_t *label;
    float FrameOptions::*value;
    int y;
    bool distance = false;
};

constexpr std::array render_settings{
    RenderSetting{L"Radius", &FrameOptions::ao_radius, 264, true},
    RenderSetting{L"Strength", &FrameOptions::ao_intensity, 300},
    RenderSetting{L"Maximum distance", &FrameOptions::reflection_range, 430, true},
    RenderSetting{L"Strength", &FrameOptions::reflection_strength, 461},
    RenderSetting{L"Filter scale", &FrameOptions::shadow_filter_scale, 270},
    RenderSetting{L"Scale (cd/m\u00B2)", nullptr, 430},
    RenderSetting{L"Yaw (\u00B0)", nullptr, 461},
    RenderSetting{L"Sample limit", nullptr, 173},
    RenderSetting{L"Maximum bounces", nullptr, 212},
    RenderSetting{L"Near clip", nullptr, 173, true},
    RenderSetting{L"Far clip", nullptr, 212, true},
    RenderSetting{L"Probe spacing", &FrameOptions::probe_spacing, 230, true},
    RenderSetting{L"Trace radius", &FrameOptions::probe_radius, 268, true},
    RenderSetting{L"Strength", &FrameOptions::probe_strength, 306},
};
static_assert(render_settings.size() == static_cast<unsigned>(RenderParameter::Count));

constexpr std::array category_labels{L"Lighting", L"Indirect lighting", L"Display", L"Geometry", L"Reference", L"Camera"};
constexpr std::array shape_labels{L"Box", L"Column", L"Mesh", L"Point light", L"Spotlight", L"Group"};
constexpr std::array light_color_fields{Field::LightRed, Field::LightGreen, Field::LightBlue};
constexpr std::array light_direction_fields{Field::LightDirectionX, Field::LightDirectionY, Field::LightDirectionZ};
using scene::MaterialProperty;

unsigned number(Action action) {
    return static_cast<unsigned>(action);
}

using theme::fill;
using theme::label;
using theme::rounded;
using controls::contains;
using controls::control_text;

std::wstring display_number(float value) {
    return std::format(L"{:.6g}", value);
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
    body_ = theme::create_font(theme::FontRole::Body);
    heading_ = theme::create_font(theme::FontRole::Heading);
    title_ = theme::create_font(theme::FontRole::Title);
    field_background_ = CreateSolidBrush(control_fill);
    panel_background_ = CreateSolidBrush(panel);

    window_.set_handler([this](UINT type, WPARAM wparam, LPARAM lparam) {
        return message(type, wparam, lparam);
    });
    try {
        toolbar_icons_.open(window_.handle(), body_);
        button(Action::Open, L"File");
        button(Action::MinimizeWindow, L"Minimize window");
        button(Action::ToggleMaximizeWindow, L"Maximize window");
        button(Action::Close, L"Close window");
        button(Action::LayoutMenu, L"Layout");
        button(Action::ToggleViewportFocus, L"Toggle viewport focus");
        button(Action::FrameSelection, L"Frame selection");
        button(Action::ToggleTransformSpace, L"World");
        button(Action::SelectTool, L"Select");
        button(Action::MoveTool, L"Move");
        button(Action::ViewModeMenu, L"Final lighting");
        button(Action::Capture, L"Save PNG");
        button(Action::Inspector, L"Details");
        button(Action::Settings, L"Scene settings");
        button(Action::EditorSettings, L"Settings");
        button(Action::ShowAssets, L"Content");
        button(Action::ToggleOutputLog, L"Output Log");
        button(Action::ToggleDiagnostics, L"Diagnostics");
        utilization_readout_ = control(L"STATIC", L"GPU \u2014   \u00b7   CPU \u2014", utilization_id, SS_RIGHT | SS_CENTERIMAGE);
        button(Action::ImportAsset, L"Import");
        button(Action::PlaceAsset, L"Place");
        button(Action::ReimportAsset, L"Reimport");
        button(Action::ChooseParent, L"Set parent");
        button(Action::DeleteObject, L"Delete selection");
        details_sections_.create(window_.handle(), body_);
        button(Action::ResetMaterial, L"Reset overrides...");
        material_inspector_.open(window_.handle(), window_.viewport(), body_, heading_,
                                 [this](scene::EntityId entity, MaterialProperty property, unsigned channel,
                                        std::wstring value) {
            Event edit{Action::CommitMaterialProperty, static_cast<int>(channel), std::move(value),
                       static_cast<unsigned>(property), entity};
            queue_scene_event(std::move(edit));
        });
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

        outliner_.open(window_.handle(), body_, heading_, [this](Action action, int index, scene::EntityId entity) {
            Event event{action, index};
            event.entity = entity;
            queue_scene_event(std::move(event));
        });
        asset_list_ = control(L"LISTBOX", L"", asset_list_id, LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
                             LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP);
        theme::style_scrollbars(asset_list_);
        SendMessageW(asset_list_, LB_SETITEMHEIGHT, 0, 28);
        asset_grid_ = control(L"LISTBOX", L"", asset_grid_id, LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
                              LBS_NOINTEGRALHEIGHT | LBS_MULTICOLUMN | WS_HSCROLL | WS_TABSTOP);
        SendMessageW(asset_grid_, LB_SETCOLUMNWIDTH, asset_card_width, 0);
        SendMessageW(asset_grid_, LB_SETITEMHEIGHT, 0, asset_card_height);
        theme::style_scrollbars(asset_grid_);
        asset_search_ = controls::search_field(window_.handle(), body_, asset_search_id, L"Find assets");
        constexpr std::array dock_tab_labels{L"Outliner", L"Details", L"Content"};
        for (unsigned index = 0; index < dock_tabs_.size(); ++index) {
            dock_tabs_[index] = control(L"BUTTON", dock_tab_labels[index], dock_tab_base + index, BS_OWNERDRAW | WS_TABSTOP);
        }
        for (unsigned index = 0; index < fields_.size(); ++index) {
            HWND field = control(L"EDIT", L"", field_base + index, ES_AUTOHSCROLL | WS_TABSTOP);
            SendMessageW(field, EM_SETLIMITTEXT, index == 0 ? 96 : 24, 0);
            SendMessageW(field, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 6));
            SetWindowSubclass(field, edit_message, index, reinterpret_cast<DWORD_PTR>(this));
            fields_[index] = field;
        }
        auto shortcuts = editor_accelerators();
        window_.set_shortcuts(shortcuts);
        output_log_.create(window_.handle(), body_, heading_);
        scene_tabs_.create(window_.handle(), body_, [this](int index) { events_.push_back({Action::OpenProjectScene, index}); },
                           [this] { events_.push_back({Action::ProjectScenes, 1}); },
                           [this] { events_.push_back({Action::NewScene}); });
        window_.use_client_caption(WorkspaceLayout::title_height);
        layout();
        sync_panels();
        sync_asset_browser();
    } catch (...) {
        window_.set_handler({});
        scene_tabs_.close();
        output_log_.close();
        material_inspector_.close();
        outliner_.close();
        toolbar_icons_.close();
        DeleteObject(body_);
        DeleteObject(heading_);
        DeleteObject(title_);
        DeleteObject(field_background_);
        DeleteObject(panel_background_);
        throw;
    }
}

Workspace::~Workspace() {
    material_inspector_.close();
    view_picker_.close();
    scene_tabs_.close();
    output_log_.close();
    window_.set_handler({});
    outliner_.close();
    toolbar_icons_.close();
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
    return controls::create(window_.handle(), body_, type, value, id, style);
}

HWND Workspace::button(Action action, const wchar_t *value) {
    const auto handle = control(L"BUTTON", value, number(action), BS_OWNERDRAW | WS_TABSTOP);
    buttons_.push_back({action, handle});
    toolbar_icons_.track(handle, action);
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
    regions_ = workspace_layout(client, layout_preferences_, focus_viewport_, diagnostics_visible_);
    const auto &view = regions_.viewport;
    positions.place(window_.viewport(), view.left, view.top, view.right - view.left, view.bottom - view.top);
    positions.place(scene_tabs_.handle(), WorkspaceLayout::gap, toolbar_height,
                    client.right - 2 * WorkspaceLayout::gap, WorkspaceLayout::scene_tabs_height);
    positions.place(utilization_readout_, client.right - 202, client.bottom - status_height,
                    185, status_height);
    const auto tabs = regions_.drawer_tabs;
    for (const auto action : {Action::ShowAssets, Action::ToggleOutputLog, Action::ToggleDiagnostics}) {
        ShowWindow(button_handle(action), IsRectEmpty(&tabs) ? SW_HIDE : SW_SHOWNA);
    }
    positions.place(button_handle(Action::ShowAssets), tabs.left + 10, tabs.top + 4, 105, 27);
    positions.place(button_handle(Action::ToggleOutputLog), tabs.left + 121, tabs.top + 4, 114, 27);
    positions.place(button_handle(Action::ToggleDiagnostics), tabs.left + 241, tabs.top + 4, 132, 27);
    const auto top_button = [&](Action action, int x, int width) {
        positions.place(button_handle(action), x, 7, width, 29);
    };
    const int right = static_cast<int>(client.right) - caption_controls_width;
    top_button(Action::Open, 176, 68);
    top_button(Action::Settings, right - 153, 145);
    top_button(Action::LayoutMenu, right - 251, 90);
    top_button(Action::EditorSettings, right - 293, 34);
    top_button(Action::ToggleViewportFocus, right - 333, 32);
    top_button(Action::MinimizeWindow, right + 4, 36);
    top_button(Action::ToggleMaximizeWindow, right + 44, 36);
    top_button(Action::Close, right + 84, 36);
    const auto maximize_button = button_handle(Action::ToggleMaximizeWindow);
    const std::wstring_view maximize_label = IsZoomed(window_.handle()) ? L"Restore window" : L"Maximize window";
    if (control_text(maximize_button) != maximize_label) {
        SetWindowTextW(maximize_button, maximize_label.data());
    }

    const int view_y = regions_.view_header.top + 6;
    const int tool_start = view.left + viewport_output_width + 16;
    positions.place(button_handle(Action::ViewModeMenu), view.left + 8, view_y, viewport_output_width, 28);
    positions.place(button_handle(Action::SelectTool), tool_start, view_y, 31, 28);
    positions.place(button_handle(Action::MoveTool), tool_start + 35, view_y, 31, 28);
    positions.place(button_handle(Action::FrameSelection), tool_start + 70, view_y, 31, 28);
    positions.place(button_handle(Action::ToggleTransformSpace), tool_start + 109, view_y, 62, 28);
    positions.place(button_handle(Action::Capture), (view.left + view.right) / 2 - 53,
                    regions_.view_footer.top + 4, 106, 23);

    outliner_.layout(regions_.outliner);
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
    layout_dock_tabs(positions);
    positions.apply();
    InvalidateRect(window_.handle(), nullptr, FALSE);
}

void Workspace::layout_dock_tabs(WorkspacePositions &positions) {
    std::array<bool, 3> visible{};
    for (const auto &column : {regions_.left_dock, regions_.right_dock}) {
        if (IsRectEmpty(&column.tabs)) {
            continue;
        }
        const auto &tabs = column.tabs;
        constexpr int padding = 6;
        const int width = tabs.right - tabs.left - padding;
        for (unsigned index = 0; index < column.count; ++index) {
            const auto tab_index = static_cast<unsigned>(column.panels[index]);
            const auto tab = dock_tabs_[tab_index];
            const int start = width * static_cast<int>(index) / static_cast<int>(column.count);
            const int end = width * static_cast<int>(index + 1) / static_cast<int>(column.count);
            positions.place(tab, tabs.left + start + padding, tabs.top + 4, end - start - padding, tabs.bottom - tabs.top - 7);
            visible[tab_index] = true;
        }
    }
    for (unsigned index = 0; index < dock_tabs_.size(); ++index) {
        ShowWindow(dock_tabs_[index], visible[index] ? SW_SHOWNA : SW_HIDE);
        if (visible[index]) {
            InvalidateRect(dock_tabs_[index], nullptr, FALSE);
        }
    }
}

void Workspace::layout_outliner(WorkspacePositions &positions, RECT pane) {
    positions.place(button_handle(Action::ChooseParent), pane.right - 77, pane.bottom - 37, 31, 28);
    positions.place(button_handle(Action::DeleteObject), pane.right - 41, pane.bottom - 37, 31, 28);
}

void Workspace::layout_assets(WorkspacePositions &positions, RECT pane) {
    const bool drawer = layout_preferences_.content_dock == DockSide::Bottom;
    const int width = pane.right - pane.left;
    const int actions_y = pane.top + (drawer ? 9 : 66);
    const int list_y = pane.top + (drawer ? 45 : 103);
    positions.place(asset_search_, pane.left + 8, pane.top + (drawer ? 9 : 35),
                    width - (drawer ? 222 : 16), 26);
    positions.place(button_handle(Action::ImportAsset), pane.right - 207, actions_y, 58, 26);
    positions.place(button_handle(Action::PlaceAsset), pane.right - 144, actions_y, 50, 26);
    positions.place(button_handle(Action::ReimportAsset), pane.right - 89, actions_y, 79, 26);
    positions.place(asset_list_, pane.left + 7, list_y, width - 14, pane.bottom - list_y - 6);
    positions.place(asset_grid_, pane.left + 8, list_y, width - 16, pane.bottom - list_y - 7);
    if (drawer) {
        const int card_height = std::clamp(static_cast<int>(pane.bottom) - list_y - 23, 50, asset_card_height);
        if (SendMessageW(asset_grid_, LB_GETITEMHEIGHT, 0, 0) != card_height) {
            SendMessageW(asset_grid_, LB_SETITEMHEIGHT, 0, card_height);
        }
    }
}

void Workspace::layout_details(WorkspacePositions &positions, RECT pane) {
    const int top = pane.top;
    const int side = pane.left + pane_padding;
    const int side_content_width = pane.right - side - pane_padding;
    const int axis_width = (side_content_width - 12) / 3;
    const int axis_pitch = axis_width + 6;
    const int pair_width = (side_content_width - 8) / 2;
    const auto pair = [&](Field left, Field right, int y) {
        positions.place(fields_[static_cast<unsigned>(left)], side, y, pair_width, 29);
        positions.place(fields_[static_cast<unsigned>(right)], side + pair_width + 8, y, pair_width, 29);
    };
    positions.place(button_handle(Action::Inspector), side, top + 6, side_content_width, 28);
    const auto rows = details_sections_.rows(top, selection_ == light_selection);
    positions.place(details_sections_.handle(DetailsSection::Transform), side, rows.transform, side_content_width, 28);
    positions.place(details_sections_.handle(DetailsSection::Dimensions), side, rows.dimensions, side_content_width, 28);
    positions.place(details_sections_.handle(DetailsSection::Light), side, rows.light, side_content_width, 28);
    positions.place(fields_[0], side, top + 51, side_content_width - 98, 29);
    for (int axis = 0; axis < 3; ++axis) {
        positions.place(fields_[1 + axis], side + axis * axis_pitch, rows.transform + 49, axis_width, 27);
        positions.place(fields_[4 + axis], side + axis * axis_pitch, rows.dimensions + 49, axis_width, 27);
    }
    positions.place(button_handle(Action::ResetMaterial), side, pane.bottom - 30, side_content_width, 24);
    positions.place(material_inspector_.handle(), side, rows.material, side_content_width,
                    std::max(0, static_cast<int>(pane.bottom) - rows.material - 35));
    for (int axis = 0; axis < 3; ++axis) {
        positions.place(fields_[static_cast<unsigned>(light_color_fields[axis])], side + axis * axis_pitch,
                        rows.light + 49, axis_width, 27);
        positions.place(fields_[static_cast<unsigned>(light_direction_fields[axis])], side + axis * axis_pitch,
                        rows.light + 155, axis_width, 27);
    }
    pair(Field::LightIntensity, Field::LightRange, rows.light + 98);
    pair(Field::SpotInner, Field::SpotOuter, rows.light + 207);
    const bool spotlight = selection_ >= 0 && object_shapes_[selection_] == scene::Shape::SpotLight;
    positions.place(button_handle(Action::ToggleLightShadows), side, rows.light + (spotlight ? 243 : 135), side_content_width, 25);
    positions.place(button_handle(Action::UseCamera), side, pane.bottom - 30, side_content_width, 26);

    positions.place(settings_category_, side, top + 116, side_content_width, 202);
    const int tab_width = (side_content_width - 8) / 2;
    positions.place(indirect_effects_, side, top + 153, tab_width, 28);
    positions.place(indirect_probes_, side + tab_width + 8, top + 153, tab_width, 28);
    positions.place(button_handle(Action::ToggleDiffuseProbes), side, top + 191, side_content_width, 32);
    positions.place(technique_choice_, side, top + shadow_technique_y, side_content_width, 160);
    positions.place(button_handle(Action::ToggleOcclusion), side, top + ao_toggle_y, side_content_width, 32);
    positions.place(button_handle(Action::ToggleRayOcclusion), side, top + ray_ao_toggle_y, side_content_width, 32);
    positions.place(button_handle(Action::ToggleReflections), side, top + reflection_toggle_y, side_content_width, 32);
    positions.place(button_handle(Action::ToggleHybridReflections), side, top + hybrid_reflection_y, side_content_width, 32);
    for (unsigned index = 0; index < render_fields_.size(); ++index) {
        positions.place(render_fields_[index], side + side_content_width - setting_value_width, top + render_settings[index].y,
              setting_value_width, 29);
    }
    positions.place(exposure_field_, side + side_content_width - setting_value_width, top + exposure_y, setting_value_width, 29);
    positions.place(button_handle(Action::ToggleTemporalAntialiasing), side, top + temporal_antialiasing_y, side_content_width, 32);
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
        case WM_MOUSEWHEEL: {
            const auto material = material_inspector_.handle();
            const POINT cursor{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            const auto hovered = WindowFromPoint(cursor);
            if (IsWindowVisible(material) && (hovered == material || IsChild(material, hovered))) {
                return SendMessageW(material, type, wparam, lparam);
            }
            return std::nullopt;
        }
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
            if (reinterpret_cast<HWND>(lparam) == utilization_readout_) {
                SetTextColor(context, muted);
                SetBkColor(context, theme::canvas);
                SetDCBrushColor(context, theme::canvas);
                return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
            }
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
            if (notice == BN_CLICKED && command == number(Action::MinimizeWindow)) {
                PostMessageW(window_.handle(), WM_SYSCOMMAND, SC_MINIMIZE, 0);
                return 0;
            }
            if (notice == BN_CLICKED && command == number(Action::ToggleMaximizeWindow)) {
                PostMessageW(window_.handle(), WM_SYSCOMMAND, IsZoomed(window_.handle()) ? SC_RESTORE : SC_MAXIMIZE, 0);
                return 0;
            }
            if (outliner_.command(command, notice)) {
                return 0;
            }
            if (notice == BN_CLICKED && details_sections_.toggle(command)) {
                sync_panels();
                layout();
                return 0;
            }
            if (command >= dock_tab_base && command < dock_tab_base + dock_tabs_.size() && notice == BN_CLICKED) {
                activate_dock_panel(static_cast<DockPanel>(command - dock_tab_base));
            } else if (command == asset_search_id && notice == EN_CHANGE) {
                refresh_assets(selected_asset(), false);
                InvalidateRect(window_.handle(), &regions_.assets, FALSE);
            } else if ((command == asset_list_id || command == asset_grid_id) &&
                       (notice == LBN_SELCHANGE || notice == LBN_DBLCLK)) {
                const bool grid = command == asset_grid_id;
                const auto row = SendMessageW(grid ? asset_grid_ : asset_list_, LB_GETCURSEL, 0, 0);
                SendMessageW(grid ? asset_list_ : asset_grid_, LB_SETCURSEL, row, 0);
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
            } else if (command == exposure_id && notice == EN_KILLFOCUS) {
                if (auto value = control_text(exposure_field_); value != display_number(frame_.exposure_ev)) {
                    queue_scene_event({Action::CommitExposure, 0, std::move(value)});
                }
            } else if (command >= render_field_base && command < render_field_base + render_fields_.size()) {
                if (notice == EN_KILLFOCUS) {
                    const auto index = command - render_field_base;
                    wchar_t value[32]{};
                    GetWindowTextW(render_fields_[index], value, static_cast<int>(std::size(value)));
                    if (value != render_parameter_text(index)) {
                        queue_scene_event({Action::CommitRenderParameter, static_cast<int>(index), value});
                    }
                }
            } else if (const auto field = std::ranges::find(fields_, reinterpret_cast<HWND>(lparam)); field != fields_.end()) {
                if (notice == EN_KILLFOCUS) {
                    const auto index = static_cast<unsigned>(field - fields_.begin());
                    if (auto value = control_text(*field); value != field_values_[index]) {
                        Event commit{Action::CommitField, static_cast<int>(index), std::move(value)};
                        commit.entity = selection_entity_;
                        queue_scene_event(std::move(commit));
                    }
                }
            } else if (notice <= 1) {
                const HWND focused = GetFocus();
                if (notice == 1 && theme::is_text_field(focused)) {
                    if (command == number(Action::Undo)) {
                        SendMessageW(focused, EM_UNDO, 0, 0);
                        return 0;
                    }
                    if (command == number(Action::Redo)) {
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
    fill(dc, client, theme::canvas);
    constexpr auto title_height = WorkspaceLayout::title_height;
    fill(dc, {0, 0, client.right, toolbar_height}, frame_color);
    fill(dc, {0, title_height - 1, client.right, title_height}, line);
    rounded(dc, {14, 10, 38, 34}, theme::selected, 8);
    label(dc, heading_, {14, 10, 38, 34}, L"T", text, DT_CENTER);
    label(dc, title_, {48, 0, 167, title_height}, L"TajsEngine", text);
    const auto project_right = std::max(253L, client.right - caption_controls_width - 343);
    label(dc, body_, {252, 0, project_right, title_height}, project_name_, text, DT_CENTER);

    for (auto pane : {regions_.outliner, regions_.details, regions_.assets}) {
        if (!IsRectEmpty(&pane)) {
            const auto &tabs = pane.left == regions_.left_dock.tabs.left ? regions_.left_dock.tabs : regions_.right_dock.tabs;
            if (!IsRectEmpty(&tabs) && tabs.left == pane.left && tabs.bottom == pane.top) {
                pane.top = tabs.top;
            }
            theme::framed(dc, pane, panel);
        }
    }
    outliner_.paint_header(dc);
    const auto &assets = regions_.assets;
    if (!IsRectEmpty(&assets)) {
        const bool drawer = layout_preferences_.content_dock == DockSide::Bottom;
        const int separator = assets.top + (drawer ? 41 : 99);
        if (!drawer) {
            label(dc, heading_, {assets.left + 12, assets.top, assets.right - 8, assets.top + 34}, L"Content", text);
        }
        fill(dc, {assets.left + 8, separator, assets.right - 8, separator + 1}, line);
        if (asset_rows_.empty()) {
            label(dc, body_, {assets.left + 13, separator + 7, assets.right - 12, separator + 41},
                  assets_.empty() ? L"Import a glTF mesh to add it to this project." : L"No matching assets", muted);
        }
    }
    if (!IsRectEmpty(&regions_.drawer_tabs)) {
        theme::framed(dc, regions_.drawer_tabs, frame_color);
    }
    if (!IsRectEmpty(&regions_.diagnostics)) {
        paint_diagnostics(dc);
    }

    const auto &view = regions_.viewport;
    auto viewport_shell = regions_.view_header;
    viewport_shell.bottom = regions_.view_footer.bottom;
    theme::framed(dc, viewport_shell, frame_color);
    fill(dc, {view.left - 1, view.top - 1, view.right + 1, view.bottom + 1}, theme::canvas);
    const int readout_start = view.left + viewport_output_width + (move_tool_ ? 197 : 129);
    const bool header_has_space = view.right - readout_start >= 172;
    const auto footer = regions_.view_footer;
    const LONG capture_start = (view.left + view.right) / 2 - 60;
    const LONG capture_end = capture_start + 120;
    if (!timing_label_.empty()) {
        if (header_has_space) {
            const auto previous_font = SelectObject(dc, body_);
            SIZE extent{};
            GetTextExtentPoint32W(dc, timing_label_.data(), static_cast<int>(timing_label_.size()), &extent);
            SelectObject(dc, previous_font);
            const int end = view.right - 7;
            const RECT badge{std::max(readout_start, end - static_cast<int>(extent.cx) - 18),
                             regions_.view_header.top + 7, end, view.top - 7};
            theme::framed(dc, badge, theme::canvas, 8);
            label(dc, body_, {badge.left + 4, badge.top, badge.right - 4, badge.bottom}, timing_label_, theme::live, DT_CENTER);
        } else {
            label(dc, body_, {capture_end, footer.top, footer.right - 10, footer.bottom},
                  timing_label_, theme::live, DT_RIGHT);
        }
    }
    if (!producer_status_.empty()) {
        label(dc, body_, {footer.left + 12, footer.top, capture_start, footer.bottom}, producer_status_, theme::warning);
    }
    if (!IsRectEmpty(&regions_.details)) {
        paint_details(dc);
    }
    for (const auto &splitter : {regions_.left_dock.splitter, regions_.right_dock.splitter}) {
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
    const auto hint = frame_.output == Output::ShadowMap ? L"Select objects in the Outliner." : L"";
    const auto info = status_.empty() ? std::wstring_view(hint) : std::wstring_view(status_);
    fill(dc, {0, client.bottom - status_height - 1, client.right, client.bottom - status_height}, line);
    if (!info.empty()) {
        label(dc, body_, {15, client.bottom - status_height, client.right - 210, client.bottom}, info, muted);
    }
    if (dragging_ != Splitter::None) {
        fill(dc, drag_guide_, theme::accent);
    }
}

void Workspace::paint_details(HDC dc) const {
    const int top = regions_.details.top;
    const int side = regions_.details.left + pane_padding;
    const int end = regions_.details.right - pane_padding;
    const int axis_width = (end - side - 12) / 3;
    const int axis_pitch = axis_width + 6;
    const int second = side + (end - side - 8) / 2 + 8;
    fill(dc, {side, top + bar, end, top + bar + 1}, line);
    if (panel_ == Panel::SceneSettings) {
        paint_settings(dc, side);
    } else if (selection_ == no_selection) {
        label(dc, heading_, {side, top + 52, end, top + 76}, L"No selection", text);
        label(dc, body_, {side, top + 79, end, top + 103}, frame_.output == Output::ShadowMap ?
              L"Select an object in the Outliner." : L"Select in the viewport or Outliner.", muted);
    } else {
        if (selection_ == light_selection) {
            label(dc, heading_, {side, top + 45, end, top + 73}, object_kind_, text);
        } else {
            const RECT badge{end - 90, top + 53, end, top + 78};
            rounded(dc, badge, theme::chrome, 8);
            label(dc, body_, {badge.left + 4, badge.top, badge.right - 4, badge.bottom},
                  object_kind_, muted, DT_CENTER);
        }
        const auto rows = details_sections_.rows(top, selection_ == light_selection);
        const auto columns = [&](int y, const std::array<std::wstring_view, 3> &names, int count = 3) {
            for (int axis = 0; axis < count; ++axis) {
                const auto x = side + axis * axis_pitch;
                label(dc, body_, {x, y, x + axis_width, y + 21}, names[axis], muted);
            }
        };
        const auto pair = [&](int y, std::wstring_view left, std::wstring_view right) {
            label(dc, body_, {side, y, second - 8, y + 21}, left, muted);
            label(dc, body_, {second, y, end, y + 21}, right, muted);
        };
        constexpr std::array<std::wstring_view, 3> axes{L"X", L"Y", L"Z"};
        if (details_sections_.open(DetailsSection::Transform)) {
            columns(rows.transform + 28, axes);
        }
        if (material_surface_) {
            const auto shape = object_shapes_[selection_];
            if (details_sections_.open(DetailsSection::Dimensions)) {
                constexpr std::array<std::wstring_view, 3> dimensions{L"Width", L"Height", L"Depth"};
                constexpr std::array<std::wstring_view, 3> column_dimensions{L"Radius", L"Height", L""};
                columns(rows.dimensions + 28,
                        shape == scene::Shape::Mesh ? axes : shape == scene::Shape::Column ? column_dimensions : dimensions,
                        shape == scene::Shape::Column ? 2 : 3);
            }
        } else if (field_visible_[static_cast<unsigned>(Field::LightRed)] && details_sections_.open(DetailsSection::Light)) {
            const bool local = selection_ != light_selection;
            columns(rows.light + 28, {L"Linear R", L"G", L"B"});
            pair(rows.light + 77, local ? L"Intensity (cd)" : L"Illuminance (lx)", local ? L"Range" : L"");
            if (local && object_shapes_[selection_] == scene::Shape::SpotLight) {
                columns(rows.light + 134, {L"Direction X", L"Y", L"Z"});
                pair(rows.light + 186, L"Inner (\u00B0)", L"Outer (\u00B0)");
            }
        }
    }
}

void Workspace::paint_diagnostics(HDC dc) const {
    const auto area = regions_.diagnostics;
    theme::framed(dc, area, panel);
    const int x = area.left + 14;
    const int top = area.top + 7;
    label(dc, heading_, {x, top, area.right - 14, top + 24}, L"GPU pass timings", text);
    label(dc, body_, {x, top, area.right - 14, top + 24}, diagnostic_provider_, muted, DT_RIGHT);
    constexpr std::array names{L"Culling", L"Shadows", L"Surfaces", L"Visibility", L"Occlusion", L"Probes",
                                L"Lighting", L"Reflections", L"Materials", L"Reference", L"Reconstruction", L"Preview"};
    static_assert(names.size() == static_cast<unsigned>(Stage::Count));
    constexpr int row_pitch = 21;
    const int rows = std::max(1, (static_cast<int>(area.bottom) - top - 30) / row_pitch);
    const int width = std::max(160, (static_cast<int>(area.right) - x - 12) / 2);
    unsigned slot = 0;
    for (unsigned index = 0; index < names.size(); ++index) {
        const auto time = diagnostic_timings_.milliseconds[index];
        if (time <= 0 || slot >= static_cast<unsigned>(rows * 2)) {
            continue;
        }
        const auto y = top + 26 + static_cast<int>(slot % rows) * row_pitch;
        const auto column = x + static_cast<int>(slot / rows) * width;
        label(dc, body_, {column, y, column + width - 75, y + row_pitch}, names[index], muted);
        label(dc, body_, {column + width - 72, y, column + width - 12, y + row_pitch},
              std::format(L"{:.2f} ms", time), theme::live, DT_RIGHT);
        ++slot;
    }
    if (slot == 0) {
        label(dc, body_, {x, top + 26, area.right - 14, top + 48}, L"Waiting for a completed frame", muted);
    }
}

void Workspace::paint_settings(HDC dc, int side) const {
    const int top = regions_.details.top;
    const int end = regions_.details.right - pane_padding;
    const auto parameter = [&](RenderParameter parameter) {
        const auto &setting = render_settings[static_cast<unsigned>(parameter)];
        label(dc, body_, {side, top + setting.y, end - setting_value_width - 8, top + setting.y + 29}, setting.label, muted);
    };
    label(dc, heading_, {side, top + 52, end, top + 80}, L"Render settings", text);
    label(dc, body_, {side, top + 82, end, top + 107}, L"Saved with this scene", muted);
    switch (category_) {
        case SettingsCategory::Lighting:
            label(dc, heading_, {side, top + 171, end, top + 199}, L"Shadows", text);
            label(dc, body_, {side, top + 202, end, top + shadow_technique_y}, L"Technique", muted);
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
            label(dc, body_, {side, top + exposure_y, side + 160, top + exposure_y + 29}, L"Exposure (EV)", muted);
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
    if (details_sections_.paint(item, heading_) || outliner_.paint_row(item)) {
        return;
    }
    const HDC dc = item.hDC;
    if (item.CtlID == asset_list_id || item.CtlID == asset_grid_id) {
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
        const bool selected = (item.itemState & ODS_SELECTED) != 0;
        if (item.CtlID == asset_grid_id) {
            const RECT card{rect.left + 3, rect.top + 3, rect.right - 5, rect.bottom - 4};
            if (selected) {
                rounded(dc, card, accent, 12);
                auto inset = card;
                InflateRect(&inset, -1, -1);
                rounded(dc, inset, theme::selected, 10);
            } else {
                theme::framed(dc, card, theme::chrome);
            }
            const int x = (card.left + card.right) / 2;
            const int icon_y = (card.top + card.bottom - 22) / 2;
            const int radius = card.bottom - card.top >= 69 ? 17 : 10;
            icons::mesh(dc, x, icon_y, radius, selected ? accent : muted);
            label(dc, body_, {card.left + 7, card.bottom - 25, card.right - 7, card.bottom - 3}, value,
                  selected ? text : muted, DT_CENTER);
            if (item.itemState & ODS_FOCUS) {
                fill(dc, {card.left + 8, card.bottom - 3, card.right - 8, card.bottom - 2}, accent);
            }
            return;
        }
        if (selected) {
            rounded(dc, {rect.left + 3, rect.top + 1, rect.right - 3, rect.bottom - 1}, control_fill, 8);
            fill(dc, {rect.left + 3, rect.top + 7, rect.left + 5, rect.bottom - 7}, accent);
        }
        label(dc, body_, {rect.left + 10, rect.top, rect.left + 30, rect.bottom}, L"\u25c7",
              (item.itemState & ODS_SELECTED) ? accent : muted);
        label(dc, body_, {rect.left + 32, rect.top, rect.right - 5, rect.bottom}, value, text);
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
            std::pair{Action::ToggleGpuCulling, frame_.gpu_frustum_culling}
        };
        const auto toggle = std::ranges::find(toggles, action, &std::pair<Action, bool>::first);
        const auto active_tab = [&](const DockColumn &dock) {
            return dock.count > 1 && item.CtlID == dock_tab_base + static_cast<unsigned>(dock.active);
        };
        const bool active_dock_tab = active_tab(regions_.left_dock) || active_tab(regions_.right_dock);
        const bool active = active_dock_tab || action == (move_tool_ ? Action::MoveTool : Action::SelectTool) ||
                            (action == Action::ShowAssets && !IsRectEmpty(&regions_.assets)) ||
                            (action == Action::ToggleOutputLog && layout_preferences_.output_log_visible && !focus_viewport_) ||
                            (action == Action::ToggleDiagnostics && !IsRectEmpty(&regions_.diagnostics)) ||
                            (action == Action::ToggleViewportFocus && focus_viewport_) ||
                            (action == Action::ToggleTransformSpace && local_transform_space_) ||
                            (action == Action::Inspector && panel_ == Panel::Inspector) ||
                            (action == Action::Settings && panel_ == Panel::SceneSettings) ||
                            item.CtlID == (probe_settings_ ? indirect_probes_id : indirect_effects_id);
        const bool enabled = !(item.itemState & ODS_DISABLED);
        const auto rect = item.rcItem;
        POINT origin{};
        MapWindowPoints(item.hwndItem, window_.handle(), &origin, 1);
        const bool on_panel = PtInRect(&regions_.outliner, origin) || PtInRect(&regions_.details, origin) ||
                              PtInRect(&regions_.assets, origin) || PtInRect(&regions_.left_dock.tabs, origin) ||
                              PtInRect(&regions_.right_dock.tabs, origin);
        const auto surface = on_panel ? panel : frame_color;
        wchar_t caption[256]{};
        const auto length = GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));
        const std::wstring_view value(caption, static_cast<std::size_t>(length));
        if (action != Action::ViewModeMenu && toggle == toggles.end()) {
            auto style = theme::button_style(item, surface);
            style.selected = active;
            if (toolbar_icons_.paint(item, action, style)) {
                return;
            }
            theme::paint_button(dc, heading_, rect, value, style);
            return;
        }
        fill(dc, rect, surface);
        rounded(dc, rect, item.itemState & ODS_SELECTED ? selected_fill : enabled ? control_fill : surface);
        if (action == Action::ViewModeMenu) {
            label(dc, body_, {rect.left + 9, rect.top, rect.right - 24, rect.bottom},
                  L"Output: " + std::wstring(value), text);
            const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
            SetDCPenColor(dc, enabled ? accent : muted);
            const int x = rect.right - 13;
            const int y = (rect.top + rect.bottom) / 2;
            const POINT caret[]{{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
            Polyline(dc, caret, 3);
            SelectObject(dc, pen);
        } else {
            label(dc, body_, {rect.left + 10, rect.top, rect.right - 51, rect.bottom}, value, enabled ? text : muted);
            label(dc, heading_, {rect.right - 45, rect.top, rect.right - 10, rect.bottom},
                  toggle->second ? L"On" : L"Off", enabled && toggle->second ? accent : muted, DT_RIGHT);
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

void Workspace::queue_scene_event(Event event) {
    event.scene_session = scene_session_;
    events_.push_back(std::move(event));
}

void Workspace::set_scene(const scene::SceneDocument &document, std::span<const std::uint8_t> hidden, bool sun_hidden) {
    object_shapes_.clear();
    object_shapes_.reserve(document.objects.size());
    for (const auto &object : document.objects) {
        object_shapes_.push_back(object.shape);
    }
    outliner_.set_scene(document, hidden, sun_hidden);
}

void Workspace::set_field(Field id, const std::wstring &value, bool visible) {
    const auto index = static_cast<unsigned>(id);
    const auto field = fields_[index];
    field_values_[index] = value;
    if (GetFocus() != field) {
        SetWindowTextW(field, value.c_str());
    }
    field_visible_[static_cast<unsigned>(id)] = visible;
}

void Workspace::set_inspector(const scene::SceneDocument &document, int selection) {
    const auto *object = selection >= 0 ? &document.objects[selection] : nullptr;
    const auto entity = object ? object->id : 0;
    if ((entity != selection_entity_ || (selection == light_selection) != (selection_ == light_selection)) &&
        std::ranges::find(fields_, GetFocus()) != fields_.end()) {
        SetFocus(window_.viewport());
    }
    selection_ = selection;
    selection_entity_ = entity;
    outliner_.set_selection(entity, selection == light_selection);
    EnableWindow(button_handle(Action::ChooseParent), object != nullptr);
    EnableWindow(button_handle(Action::DeleteObject), object != nullptr);
    local_position_ = object && object->parent != 0;
    const auto position = object ? object->position : document.direction_to_light;
    const auto size = object ? object->size : DirectX::XMFLOAT3{};
    const bool local_light = object && scene::is_local_light(object->shape);
    const bool show_light = local_light || selection == light_selection;
    const bool spotlight = local_light && object->shape == scene::Shape::SpotLight;
    const bool surface = object && scene::has_geometry(object->shape);
    material_surface_ = surface;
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
    material_inspector_.set_object(surface ? object : nullptr, always_meters_);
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
    ShowWindow(button_handle(Action::ToggleTransformSpace), move_tool ? SW_SHOWNA : SW_HIDE);
    if (frame_.output != frame.output) {
        producer_status_.clear();
        timing_label_.clear();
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
    can_undo_ = can_undo;
    can_redo_ = can_redo;
    SetWindowTextW(button_handle(Action::ViewModeMenu), outputs[static_cast<unsigned>(frame_.output)].name);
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

void Workspace::set_transform_space(bool local) {
    local_transform_space_ = local;
    const auto button = button_handle(Action::ToggleTransformSpace);
    SetWindowTextW(button, local ? L"Local" : L"World");
    InvalidateRect(button, nullptr, FALSE);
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

void Workspace::set_system_load(platform::SystemLoad load) {
    if (system_load_ == load) {
        return;
    }
    system_load_ = load;
    const auto percent = [](int amount) { return amount >= 0 ? std::format(L"{}%", amount) : std::wstring(L"\u2014"); };
    const auto caption = std::format(L"GPU {}   \u00b7   CPU {}", percent(load.gpu), percent(load.cpu));
    SetWindowTextW(utilization_readout_, caption.c_str());
}

void Workspace::set_timings(const PassTimings &timings, const FramePlan &plan, unsigned path_samples, float fps) {
    if (!IsRectEmpty(&regions_.diagnostics) &&
        (timings.milliseconds != diagnostic_timings_.milliseconds ||
         provider_label(plan.output_producer.effective) != diagnostic_provider_)) {
        diagnostic_timings_ = timings;
        diagnostic_provider_ = provider_label(plan.output_producer.effective);
        InvalidateRect(window_.handle(), &regions_.diagnostics, FALSE);
    }
    std::wstring timing;
    if (plan.available() && plan.requested.output == Output::PathReference) {
        timing = std::format(L"{}/{} spp", path_samples, plan.requested.reference_samples);
    }
    if (plan.available() && gpu_timings_) {
        const double duration = std::accumulate(timings.milliseconds.begin(), timings.milliseconds.end(), 0.0);
        if (duration > 0.0) {
            if (!timing.empty()) {
                timing += L"  \u00b7  ";
            }
            timing += std::format(L"GPU {:.2f} ms", duration);
        }
        if (fps > 0.0f && plan.requested.output != Output::PathReference) {
            if (!timing.empty()) {
                timing += L"  \u00b7  ";
            }
            timing += std::format(L"{:.0f} FPS", fps);
        }
    }

    std::wstring fallback;
    const ProviderChoice choices[] = {plan.output_producer, plan.visibility, plan.occlusion, plan.reflections, plan.diffuse};
    for (const auto &choice : choices) {
        if (choice.fallback != FrameFallback::None) {
            fallback = std::wstring(fallback_label(choice.fallback));
            break;
        }
    }
    if (timing_label_ != timing || producer_status_ != fallback) {
        timing_label_ = std::move(timing);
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
    if (panel_ == page && !IsRectEmpty(&regions_.details)) {
        return;
    }
    panel_ = page;
    auto preferences = layout_preferences_;
    preferences.scene_settings = page == Panel::SceneSettings;
    preferences.details_visible = true;
    if (preferences.details_dock == DockSide::Left) {
        preferences.left_dock_tab = DockPanel::Details;
    } else {
        preferences.right_dock_tab = DockPanel::Details;
    }
    focus_viewport_ = false;
    apply_layout(preferences);
}

std::optional<MaterialProperty> Workspace::material_reset_menu() {
    const auto menu = CreatePopupMenu();
    for (unsigned index = 0; index < material_overrides_.size(); ++index) {
        if (material_overrides_[index]) {
            AppendMenuW(menu, MF_STRING, index + 1, scene::material_properties[index].label);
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
    const bool details_visible = !IsRectEmpty(&regions_.details);
    const bool inspect = details_visible && panel_ == Panel::Inspector;
    const bool material = inspect && material_surface_;
    const auto details = button_handle(Action::Inspector);
    const auto details_caption = panel_ == Panel::SceneSettings ? L"\u2039 Details" : L"Details";
    if (control_text(details) != details_caption) {
        SetWindowTextW(details, details_caption);
    }
    ShowWindow(details, details_visible ? SW_SHOWNA : SW_HIDE);
    const auto show = [](HWND control, bool visible) {
        ShowWindow(control, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
    };
    const bool local_light = selection_ >= 0 && scene::is_local_light(object_shapes_[selection_]);
    const bool light = selection_ == light_selection || local_light;
    const auto disclosure = [&](DetailsSection section, const wchar_t *caption, bool visible) {
        const auto handle = details_sections_.handle(section);
        if (control_text(handle) != caption) {
            SetWindowTextW(handle, caption);
        }
        show(handle, inspect && visible);
        return details_sections_.open(section);
    };
    const bool transform_open = disclosure(DetailsSection::Transform,
        selection_ == light_selection ? L"Direction toward the light" : local_position_ ? L"Transform (parent-local)" : L"Transform",
        selection_ != no_selection);
    const bool dimensions_open = disclosure(DetailsSection::Dimensions,
        material_surface_ && object_shapes_[selection_] == scene::Shape::Mesh ? L"Scale" : L"Dimensions", material_surface_);
    const bool light_open = disclosure(DetailsSection::Light, L"Lighting", light);
    for (unsigned index = 0; index < fields_.size(); ++index) {
        const auto field = static_cast<Field>(index);
        const bool expanded = field == Field::Name || (field <= Field::Z ? transform_open :
                              field <= Field::Depth ? dimensions_open : field > Field::Metallic && light_open);
        show(fields_[index], inspect && field_visible_[index] && expanded);
    }
    show(button_handle(Action::UseCamera), inspect && !material);
    show(button_handle(Action::ResetMaterial), material);
    ShowWindow(material_inspector_.handle(), material ? SW_SHOWNOACTIVATE : SW_HIDE);
    show(button_handle(Action::ToggleLightShadows), inspect && local_light && light_open);
    const bool scene_visible = details_visible && panel_ == Panel::SceneSettings;
    const bool lighting = scene_visible && category_ == SettingsCategory::Lighting;
    const bool indirect = scene_visible && category_ == SettingsCategory::Indirect;
    const bool effects = indirect && !probe_settings_;
    const bool probes = indirect && probe_settings_;
    const bool display = scene_visible && category_ == SettingsCategory::Display;
    const bool geometry = scene_visible && category_ == SettingsCategory::Geometry;
    const bool reference = scene_visible && category_ == SettingsCategory::Reference;
    const bool camera = scene_visible && category_ == SettingsCategory::Camera;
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
    const auto item = [&](Action action) {
        AppendMenuW(menu, MF_STRING, number(action), command_menu_label(action).c_str());
    };
    item(Action::OpenFile);
    item(Action::NewScene);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    item(Action::Save);
    item(Action::SaveAs);
    item(Action::SaveProject);
    item(Action::OpenLab);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (can_undo_ ? 0 : MF_GRAYED), number(Action::Undo),
                command_menu_label(Action::Undo).c_str());
    AppendMenuW(menu, MF_STRING | (can_redo_ ? 0 : MF_GRAYED), number(Action::Redo),
                command_menu_label(Action::Redo).c_str());
    AppendMenuW(menu, MF_STRING, number(Action::AddMenu), L"Add object\u2026");
    AppendMenuW(menu, MF_STRING, number(Action::ProjectScenes), L"Project scenes\u2026");
    AppendMenuW(menu, MF_STRING, number(Action::UseCamera), L"Set scene camera from viewport");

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
    GetWindowRect(button_handle(Action::Open), &anchor);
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
    GetWindowRect(from_tabs && IsWindowVisible(overflow) ? overflow : button_handle(Action::Open), &anchor);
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
    asset_rows_.clear();
    for (std::size_t index = 0; index < assets_.size(); ++index) {
        const auto &asset = assets_[index];
        if (!contains(asset.name, query)) {
            continue;
        }
        asset_rows_.push_back(index);
    }
    for (const auto control : {asset_list_, asset_grid_}) {
        const auto scroll = preserve_scroll ? SendMessageW(control, LB_GETTOPINDEX, 0, 0) : 0;
        const bool visible = IsWindowVisible(control);
        if (visible) {
            SendMessageW(control, WM_SETREDRAW, FALSE, 0);
        }
        SendMessageW(control, LB_RESETCONTENT, 0, 0);
        for (const auto index : asset_rows_) {
            const auto &asset = assets_[index];
            const auto row = SendMessageW(control, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(asset.name.c_str()));
            if (row < 0) {
                break;
            }
            if (asset.id == selected) {
                SendMessageW(control, LB_SETCURSEL, row, 0);
            }
        }
        SendMessageW(control, LB_SETTOPINDEX, scroll, 0);
        if (visible) {
            SendMessageW(control, WM_SETREDRAW, TRUE, 0);
            InvalidateRect(control, nullptr, FALSE);
        }
    }
    sync_asset_browser();
    InvalidateRect(window_.handle(), &regions_.assets, FALSE);
}

void Workspace::set_assets_busy(bool busy) {
    assets_busy_ = busy;
    sync_asset_browser();
}

scene::AssetId Workspace::selected_asset() const {
    const auto control = layout_preferences_.content_dock == DockSide::Bottom ? asset_grid_ : asset_list_;
    const auto row = SendMessageW(control, LB_GETCURSEL, 0, 0);
    return row >= 0 && static_cast<std::size_t>(row) < asset_rows_.size() ? assets_[asset_rows_[row]].id : 0;
}

void Workspace::sync_asset_browser() {
    const bool assets_visible = !IsRectEmpty(&regions_.assets);
    const auto outliner = IsRectEmpty(&regions_.outliner) ? SW_HIDE : SW_SHOWNA;
    for (const auto action : {Action::ChooseParent, Action::DeleteObject}) {
        ShowWindow(button_handle(action), outliner);
    }
    for (const auto action : {Action::ImportAsset, Action::PlaceAsset, Action::ReimportAsset}) {
        ShowWindow(button_handle(action), assets_visible ? SW_SHOWNA : SW_HIDE);
        EnableWindow(button_handle(action), !assets_busy_ && (action == Action::ImportAsset || selected_asset() != 0));
    }
    ShowWindow(asset_search_, assets_visible ? SW_SHOWNA : SW_HIDE);
    const bool grid = layout_preferences_.content_dock == DockSide::Bottom;
    const bool show_catalog = assets_visible && !asset_rows_.empty();
    ShowWindow(asset_list_, show_catalog && !grid ? SW_SHOWNA : SW_HIDE);
    ShowWindow(asset_grid_, show_catalog && grid ? SW_SHOWNA : SW_HIDE);
    InvalidateRect(button_handle(Action::ShowAssets), nullptr, FALSE);
}

LRESULT CALLBACK Workspace::edit_message(HWND field, UINT type, WPARAM wparam, LPARAM lparam, UINT_PTR id,
                                         DWORD_PTR context) {
    auto &workspace = *reinterpret_cast<Workspace *>(context);
    if (type == WM_KEYDOWN && (wparam == VK_RETURN || wparam == VK_ESCAPE)) {
        if (wparam == VK_ESCAPE) {
            if (id >= render_subclass_base) {
                SetWindowTextW(field, workspace.render_parameter_text(static_cast<unsigned>(id - render_subclass_base)).c_str());
            } else if (id == exposure_subclass) {
                SetWindowTextW(field, display_number(workspace.frame_.exposure_ev).c_str());
            } else {
                SetWindowTextW(field, workspace.field_values_[id].c_str());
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
