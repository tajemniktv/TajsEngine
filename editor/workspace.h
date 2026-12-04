#pragma once

#include "editor/render_preferences.h"
#include "editor/output_log.h"
#include "editor/project_scene_tabs.h"
#include "editor/scene_tools.h"
#include "editor/viewport_views.h"
#include "editor/workspace_layout.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/document.h"

#include <array>
#include <span>

namespace tajs::editor {

constexpr int no_selection = -1;
constexpr int light_selection = -2;

enum class Action : unsigned {
    AddGroup = 520, ChooseParent, SetParent,
    Open = 100, Save, SaveAs, NewScene, OpenLab, Capture = 106, Close, OpenFile,
    Undo, Redo, SelectTool, MoveTool, AddBox, AddColumn, DeleteObject, OpenColor, UseCamera,
    Bookmark, RestoreCamera, ResetCamera, Inspector, Settings, EditorSettings, ProjectScenes,
    ShowOutliner, ShowAssets, ImportAsset, PlaceAsset, ReimportAsset,
    ToggleOcclusion = 304, ToggleReflections, ResetSettings = 307,
    AddPointLight = 309, AddSpotLight, ToggleLightShadows, ToggleGpuCulling,
    ChooseEnvironment, ClearEnvironment, ToggleRayOcclusion, SaveProject,
    ToggleHybridReflections, ToggleTemporalAntialiasing, ToggleDiffuseProbes,
    SelectObject = 400, CommitField, CancelField, SetOutput, SetTechnique, CommitExposure, CancelExposure,
    CommitRenderParameter, OpenProjectScene,
    AddMenu = 600, LayoutMenu, ToggleViewportFocus, FrameSelection, SearchOutliner, SaveWorkspaceLayout,
    ToggleObjectVisibility, ShowAllObjects, ViewModeMenu, ToggleOutputLog,
    EditMaterial, ResetMaterial, ToggleMaterialSidedness, MaterialSurface, MaterialTextures,
    MaterialBaseColorTexture, MaterialMetallicRoughnessTexture, MaterialNormalTexture, MaterialOcclusionTexture,
    MaterialEmissiveTexture, MaterialOptics, ToggleOpticalValue
};

enum class Field : unsigned {
    Name, X, Y, Z, Width, Height, Depth, Roughness, Metallic,
    LightRed, LightGreen, LightBlue, LightIntensity, LightRange,
    LightDirectionX, LightDirectionY, LightDirectionZ, SpotInner, SpotOuter,
    Opacity, AlphaCutoff, NormalScale, OcclusionStrength, EmissionRed, EmissionGreen, EmissionBlue,
    OpticalX, OpticalY, OpticalZ, Count
};
enum class RenderParameter : unsigned {
    AoRadius, AoIntensity, ReflectionRange, ReflectionStrength, ShadowFilterScale, EnvironmentStrength, EnvironmentYaw,
    ReferenceSamples, ReferenceBounces, CameraNear, CameraFar, ProbeSpacing, ProbeRadius, ProbeStrength, Count
};

struct Event {
    Action action;
    int index = 0;
    std::wstring value{};
    unsigned material_property = 0;
};

class WorkspacePositions;

class Workspace {
public:
    explicit Workspace(platform::Window &window);
    ~Workspace();
    Workspace(const Workspace &) = delete;
    Workspace &operator=(const Workspace &) = delete;

    std::vector<Event> take_events();
    void set_scene(const scene::SceneDocument &document, std::span<const std::uint8_t> hidden, bool sun_hidden);
    void set_inspector(const scene::SceneDocument &document, int selection);
    void update_drag(DirectX::XMFLOAT3 local_position, bool dirty);
    void set_view(std::wstring scene_name, std::wstring project_name, bool dirty, bool move_tool, bool can_undo, bool can_redo,
                  renderer::FrameOptions frame, const EditorPreferences &preferences, const scene::SceneDocument &document);
    void set_status(std::wstring message);
    void set_timings(const renderer::PassTimings &timings, const renderer::FramePlan &plan, unsigned path_samples, float fps);
    enum class Panel { Inspector, Material, SceneSettings };
    void show_panel(Panel page);
    void show_project_scenes(const scene::Project &project, const std::filesystem::path &active_scene, bool from_tabs);
    void set_project_scene_tabs(const scene::Project &project, const std::filesystem::path &active_scene);
    void show_asset_browser(bool visible);
    void toggle_asset_browser();
    void toggle_output_log();
    void show_add_menu();
    void show_layout_menu();
    void show_view_picker();
    void toggle_viewport_focus();
    void search_outliner();
    void restore_layout(WorkspacePreferences preferences);
    const WorkspacePreferences &layout_preferences() const { return layout_preferences_; }
    void set_assets(const scene::Project &project, scene::AssetId selected = 0);
    void set_assets_busy(bool busy);
    scene::AssetId selected_asset() const;
    void show_open_menu();
    void show_parent_menu(const scene::SceneDocument &document, int selection);
    std::optional<DirectX::XMFLOAT3> pick_color(DirectX::XMFLOAT3 color);
    enum class MaterialTextureAction { None, Choose, Clear, Reset };
    MaterialTextureAction material_texture_menu(const scene::SceneObject &object, scene::MaterialProperty property);
    std::optional<scene::MaterialProperty> material_reset_menu();
    enum class MaterialPage { Surface, Optics, Textures };
    void show_material_page(MaterialPage page);

private:
    enum class SettingsCategory : unsigned { Lighting, Indirect, Display, Geometry, Reference, Camera };
    enum class Splitter { None, Outliner, Details, Drawer };

    struct Button {
        Action action;
        HWND handle;
    };

    struct ObjectRow {
        int object;
        unsigned depth;
        std::wstring name;
        bool hidden;
    };

    struct AssetRow {
        scene::AssetId id;
        std::wstring name;
    };

    HWND button(Action action, const wchar_t *label);
    HWND control(const wchar_t *type, const wchar_t *text, unsigned id, DWORD style);
    HWND combo(unsigned id);
    HWND number_field(unsigned id, UINT_PTR subclass);
    HWND button_handle(Action action) const;
    std::optional<LRESULT> message(UINT type, WPARAM wparam, LPARAM lparam);
    void layout();
    void layout_details(WorkspacePositions &positions, RECT pane);
    void layout_outliner(WorkspacePositions &positions, RECT pane);
    void layout_assets(WorkspacePositions &positions, RECT pane);
    void apply_layout(WorkspacePreferences preferences);
    Splitter splitter_at(POINT point) const;
    void update_splitter(POINT point);
    void refresh_outliner(bool preserve_scroll);
    void select_outliner_row();
    void refresh_assets(scene::AssetId selected, bool preserve_scroll);
    void paint();
    HDC paint_buffer(HDC destination, const RECT &client);
    void paint_content(HDC dc, const RECT &client) const;
    void paint_details(HDC dc) const;
    void paint_material(HDC dc, int side, int end) const;
    void refresh_optical_fields();
    void refresh_material_textures();
    void paint_settings(HDC dc, int side) const;
    void paint_control(const DRAWITEMSTRUCT &item) const;
    void set_field(Field field, const std::wstring &value, bool visible);
    bool field_on_panel(Field field) const;
    void sync_panels();
    void sync_asset_browser();
    void refresh_settings();
    void update_title();
    void invalidate_viewport_readouts() const;
    void invalidate_status() const;
    float render_parameter_value(unsigned index) const;
    std::wstring render_parameter_text(unsigned index) const;
    static LRESULT CALLBACK edit_message(HWND field, UINT message, WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR context);
    static LRESULT CALLBACK outliner_message(HWND list, UINT message, WPARAM wparam, LPARAM lparam,
                                             UINT_PTR id, DWORD_PTR context);

    platform::Window &window_;
    std::vector<Button> buttons_;
    std::array<HWND, static_cast<unsigned>(Field::Count)> fields_{};
    std::array<bool, static_cast<unsigned>(Field::Count)> field_visible_{};
    std::wstring material_name_;
    std::array<bool, static_cast<unsigned>(scene::MaterialProperty::Count)> material_overrides_{};
    bool material_surface_ = false;
    bool material_mesh_ = false;
    bool material_double_sided_ = false;
    static constexpr auto first_optical_property = static_cast<unsigned>(scene::MaterialProperty::IndexOfRefraction);
    static constexpr auto optical_property_count = static_cast<unsigned>(scene::MaterialProperty::Unlit) -
                                                   first_optical_property + 1;
    std::array<scene::MaterialValue, optical_property_count> optical_values_{};
    std::array<std::wstring, scene::material_texture_count> material_texture_names_{};
    std::array<bool, scene::material_texture_count> material_texture_available_{};
    MaterialPage material_page_ = MaterialPage::Surface;
    unsigned optical_property_ = 0;
    unsigned material_texture_group_ = 0;
    HWND optical_choice_ = nullptr;
    HWND texture_group_ = nullptr;
    std::array<HWND, static_cast<unsigned>(RenderParameter::Count)> render_fields_{};
    HWND outliner_ = nullptr;
    HWND asset_list_ = nullptr;
    HWND outliner_search_ = nullptr;
    HWND asset_search_ = nullptr;
    HWND technique_choice_ = nullptr;
    HWND exposure_field_ = nullptr;
    HWND settings_category_ = nullptr;
    HWND indirect_effects_ = nullptr;
    HWND indirect_probes_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    HFONT title_ = nullptr;
    HBRUSH field_background_ = nullptr;
    HBRUSH panel_background_ = nullptr;
    HDC paint_dc_ = nullptr;
    HBITMAP paint_bitmap_ = nullptr;
    SIZE paint_size_{};
    std::vector<Event> events_;
    std::vector<scene::Shape> object_shapes_;
    std::vector<ObjectRow> objects_;
    std::vector<std::size_t> object_rows_;
    bool local_position_ = false;
    std::vector<AssetRow> assets_;
    std::vector<std::size_t> asset_rows_;
    bool assets_busy_ = false;
    std::wstring scene_name_;
    std::wstring project_name_;
    std::wstring object_kind_;
    std::wstring status_;
    std::wstring timing_label_;
    std::wstring timing_compact_;
    std::wstring producer_label_;
    std::wstring producer_status_;
    COLORREF color_ = 0;
    ViewPicker view_picker_;
    OutputLog output_log_;
    ProjectSceneTabs scene_tabs_;
    WorkspacePreferences layout_preferences_;
    WorkspaceLayout regions_;
    bool focus_viewport_ = false;
    Splitter dragging_ = Splitter::None;
    POINT drag_origin_{};
    RECT drag_guide_{};
    WorkspacePreferences drag_preferences_;
    int selection_ = no_selection;
    bool dirty_ = false;
    bool move_tool_ = false;
    Panel panel_ = Panel::Inspector;
    bool probe_settings_ = false;
    bool gpu_timings_ = true;
    bool always_meters_ = false;
    bool light_shadows_ = false;
    SettingsCategory category_ = SettingsCategory::Lighting;
    renderer::FrameOptions frame_;
    scene::Environment environment_;
    float camera_near_m_ = scene::Camera::near_clip;
    float camera_far_m_ = scene::Camera::far_clip;
};

} // namespace tajs::editor
