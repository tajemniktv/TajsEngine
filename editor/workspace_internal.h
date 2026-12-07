#pragma once

#include "engine/assets/derived_data_preferences.h"

#include "editor/workspace.h"
#include "editor/workspace_layout.h"
#include "engine/core/log.h"
#include "engine/platform/window.h"
#include "engine/ui/text_edit.h"

#include <array>
#include <functional>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace tajs::editor {
struct Workspace::State {
    using Box = ui::Rect;
    using Item = ui::Widget;
    using Color = ui::Color;

    enum class Icon : wchar_t {
        None = 0,
        Sun = 0xe706,
        ChevronDown = 0xe70d,
        Plus = 0xe710,
        More = 0xe712,
        Settings = 0xe713,
        Link = 0xe71b,
        Filter = 0xe71c,
        Search = 0xe721,
        Camera = 0xe722,
        Reset = 0xe72c,
        Check = 0xe73e,
        Delete = 0xe74d,
        Save = 0xe74e,
        Spot = 0xe754,
        ChevronRight = 0xe76c,
        Globe = 0xe774,
        Redo = 0xe7a6,
        Undo = 0xe7a7,
        Box = 0xe7b8,
        Move = 0xe7c2,
        Select = 0xe7c9,
        FolderOpen = 0xe838,
        Eye = 0xe890,
        Log = 0xe8a5,
        Grid = 0xe8a9,
        Folder = 0xe8b7,
        Image = 0xe8b9,
        Close = 0xe8bb,
        Group = 0xe902,
        Minimize = 0xe921,
        Maximize = 0xe922,
        Restore = 0xe923,
        Focus = 0xe92d,
        Layout = 0xe952,
        Frame = 0xe9a6,
        Diagnostics = 0xe9d9,
        Light = 0xea80,
        Hierarchy = 0xf168,
        List = 0xe8fd,
        EyeOff = 0xed1a,
        Mesh = 0xe914,
        Material = 0xe790
    };

    struct MenuItem {
        std::string           id;
        std::wstring          label;
        std::function<void()> choose{};
        bool                  enabled = true;
        std::wstring_view     keywords{};
        std::wstring_view     tooltip{};
        unsigned              shortcut = 0;
        std::vector<MenuItem> children{};
    };

    struct Edit : ui::TextEdit {
        Edit(std::string name, std::wstring value, std::function<void(std::wstring)> apply)
            : ui::TextEdit(value), id(std::move(name)), original(std::move(value)), commit(std::move(apply)) {}

        std::string                       id;
        std::wstring                      original;
        std::function<void(std::wstring)> commit;
    };

    struct SliderEdit {
        std::string id;
        float       pending = 0;
    };

    struct CachePreferencesForm {
        assets::DerivedDataPreferences draft;
        assets::DerivedDataPreferences saved;
        std::wstring                   budget;
        std::wstring                   status;
        std::uint64_t                  used_bytes = 0;
    };

    struct ProjectSettingsForm {
        scene::ProjectRenderSettings draft;
        std::string                  layer{};
        std::wstring                 profile_name{};
        std::wstring                 search{};
        float                        scroll_y = 0;
        std::optional<std::size_t>   group{};
    };

    struct SettingsForm {
        EditorPreferences                                 editor;
        CachePreferencesForm                              cache;
        std::optional<ProjectSettingsForm>                project;
        std::function<void(EditorPreferences)>            apply_editor;
        std::function<void(scene::ProjectRenderSettings)> apply_project;
        std::wstring                                      error;
        std::wstring                                      cache_diagnostic;
        std::wstring                                      status;
        float                                             editor_scroll = 0.0F;
        bool                                              project_tab = false;
        bool                                              detached = true;
    };

    struct Modal {
        Modal();
        std::wstring                           title;
        std::wstring                           message;
        std::wstring                           error;
        std::function<void(unsigned)>          respond;
        std::function<void(DirectX::XMFLOAT3)> apply_color;
        std::function<void(std::wstring)>      apply_text;
        std::wstring                           entry;
        std::wstring                           confirm_button;
        std::wstring                           accept_button = L"Save";
        std::wstring                           alternate_button = L"Discard";
        DirectX::XMFLOAT3                      color{};
    };

    struct OutlinerRow {
        scene::EntityId entity = 0;
        int             object = no_selection;
        unsigned        depth = 0;
        std::wstring    name;
        Icon            glyph = Icon::Group;
        bool            hidden = false;
    };

    enum class AssetFilter { All, Meshes, Materials, Textures, Compositions, Levels };

    enum class Splitter { LeftDock, RightDock, Drawer };

    enum LogLevel { All, Debug, Info, Warning, Error };

    explicit State(platform::Window& window) : window(window) {}
    Profile profile;

    static constexpr Color canvas = ui::rgb(0x191a29U), header = ui::rgb(0x202132U), panel = ui::rgb(0x242637U), field = ui::rgb(0x2e3044U),
                           border = ui::rgb(0x3c3e55U), selected = ui::rgb(0x4a3c65U), text = ui::rgb(0xe2e7faU),
                           muted = ui::rgb(0xaeb7d5U), accent = ui::rgb(0xca9ee6U), live = ui::rgb(0xa6d189U), warning = ui::rgb(0xef9f76U);

    static Box box(RECT r) {
        return {.x = static_cast<float>(r.left),
                .y = static_cast<float>(r.top),
                .width = static_cast<float>(r.right - r.left),
                .height = static_cast<float>(r.bottom - r.top)};
    }

    static bool inside(Box b, ui::Point p) { return p.x >= b.x && p.y >= b.y && p.x < b.x + b.width && p.y < b.y + b.height; }

    static std::wstring number(float value);
    static bool matches(std::wstring_view value, std::wstring_view query);
    static Item node(std::string id, ui::Role role, Box b, std::wstring label = {});
    static void surface(ui::DrawList& out, Box b, Color color, bool outline = false);
    static void draw_icon(ui::DrawList& out, Box b, Icon icon, Color color = text, float size = 16);
    void style_button(Item& item, Icon icon, bool active = false, bool icon_only = false, bool quiet = false, bool dropdown = false);
    static void caption(ui::DrawList& out, Box b, std::wstring_view value, Color color = text, bool heading = false,
                        ui::TextOverflow overflow = ui::TextOverflow::Ellipsis);
    static std::string key(std::string_view group, std::size_t id);
    static Item& region(Item& parent, std::string id, ui::Role role, Box b, std::wstring name = {}, Color color = panel);
    static Item& label(Item& parent, std::string id, Box b, std::wstring value, Color color = text, bool heading = false,
                       ui::TextOverflow overflow = ui::TextOverflow::Ellipsis);
    Item& button(Item& parent, std::string id, Box b, std::wstring title, std::function<void()> activate, bool enabled = true,
                 bool active = false, ui::Role role = ui::Role::Button, std::wstring value = {});
    Item& command(Item& parent, Box b, std::wstring title, Action action, bool enabled = true, bool active = false);
    Item& edit_field(Item& parent, std::string id, Box b, std::wstring title, std::wstring value, std::function<void(std::wstring)> commit,
                     bool enabled = true, bool live_edit = false);
    void slider(Item& parent, std::string id, Box b, std::wstring title, float value, std::function<void(float)> commit, bool enabled);
    Item& scroll(Item& parent, std::string id, Box b, std::wstring title, float& offset, float content_height);
    void scrollbar(Item& parent, std::string id, Box b, float& offset, float content_height);
    void splitter(Item& parent, Box b, Splitter kind);
    void dock_drag(Item& item, DockPanel panel);
    [[nodiscard]] std::optional<DockSide> dock_target(DockPanel panel, ui::Point position) const;
    [[nodiscard]] Box dock_target_rect(DockSide side) const;

    void send(Event event);
    void send_asset(AssetEvent event);
    void send_document(DocumentCommand command);
    void open_document(scene::DocumentKind kind, assets::AssetId id);
    [[nodiscard]] DocumentTab const* active_tab() const;
    [[nodiscard]] assets::AssetId active_document(scene::DocumentKind kind) const;
    [[nodiscard]] LevelDocumentViewState& level_view();
    void update_title() const;
    void request(bool layout = true);
    void arrange_workspace();
    void apply_layout(WorkspacePreferences value, bool persist = true);
    void open_menu(std::string id, Box anchor, std::vector<MenuItem> entries, bool searchable = false, bool viewport_owner = false);
    void close_menu();
    void select_menu_item(MenuItem item);
    void back_menu();
    void build_menu(Item& root);
    void build_modal(Item& root);
    void build_settings(Item& root, Box bounds);
    void build_editor_settings(Item& dialog, float width, float height);
    void apply_settings();
    void select_settings_tab(bool project);
    void build_cache_preferences(Item& dialog, float width);
    void build_project_settings(Item& dialog, float width, float height);
    void render_setting_row(Item& list, std::string const& id, float y, float width, std::size_t index,
                            scene::EffectiveRenderSettings const& settings, bool overridden,
                            std::function<void(std::optional<std::wstring>)> commit);
    void finish_modal(unsigned choice);
    void build_header(Item& root);
    void build_document_tabs(Item& root);
    void build_viewport(Item& root);
    void build_chrome(Item& root);
    void build_outliner(Item& root, Box b);
    void build_details(Item& root, Box b);
    void build_content(Item& root, Box b);
    void build_native_assets(Item& root, Box b);
    void build_content_entries(Item& dock, Box bounds, Box view, bool grid);
    struct AssetDropTarget {
        std::string                            widget;
        std::function<bool(assets::AssetKind)> accepts;
        std::function<void(assets::AssetId)>   assign;
    };
    [[nodiscard]] bool try_asset_drop(assets::AssetId asset, ui::Point point);
    void build_asset_inspector(Item& root, Box b);
    void build_asset_inspector(Item& root, Box b, assets::AssetId asset, bool document);
    void build_asset_document(Item& root, Box b, DocumentTab const& tab);
    void build_reference_results(Item& root);
    void build_add_component(Item& parent, Box area, scene::SceneObject const& selected_object);
    void build_mesh_slots(Item& parent, Box area, scene::SceneObject const& selected_object);
    void inspect_asset(assets::AssetId id);
    void open_asset_actions(assets::AssetRecord const& record, Box at);
    void ask_asset_text(std::wstring title, std::wstring initial, std::function<void(std::wstring)> apply);
    void open_asset_choices(std::string popup_id, std::string_view anchor, std::function<bool(assets::AssetRecord const&)> const& filter,
                            std::function<void(assets::AssetId)> const& choose, std::vector<MenuItem> extra = {});
    [[nodiscard]] ui::TextureId asset_thumbnail(assets::AssetId id) const;
    [[nodiscard]] AssetPreviewStatus asset_preview(assets::AssetId id) const;
    void paint_asset_preview(ui::DrawList& out, Box bounds, assets::AssetId asset, Icon icon, float icon_size) const;
    void build_log(Item& root, Box b);
    void build_diagnostics(Item& root, Box b);
    void refresh_outliner();
    void refresh_log();
    void copy_log();
    [[nodiscard]] bool write_clipboard(std::wstring_view contents) const;
    [[nodiscard]] std::wstring read_clipboard() const;
    void commit_edit(bool discard);
    void flush_edit();
    [[nodiscard]] bool menu_matches(MenuItem const& item) const;

    platform::Window&                                             window;
    ui::Tree                                                      tree;
    ui::DrawList                                                  draws;
    std::unordered_map<std::string, std::wstring>                 tooltips;
    std::string                                                   hovered_tooltip;
    std::chrono::steady_clock::time_point                         hover_time;
    bool                                                          tooltip_visible = false;
    WorkspaceLayout                                               regions_;
    WorkspacePreferences                                          layout;
    WorkspaceCommandSink                                          command_sink;
    float                                                         width = 0, height = 0;
    bool                                                          rebuild = true, repaint = true, present_dirty = true;
    bool                                                          focus_viewport = false, diagnostics_visible = false;
    ui::PointerDrag                                               docking_drag;
    ui::PointerDrag                                               hierarchy_drag;
    scene::EntityId                                               hierarchy_target = 0;
    std::optional<DockSide>                                       dock_preview;
    bool                                                          pin_log = true;
    AssetFilter                                                   native_asset_filter = AssetFilter::All;
    std::optional<bool>                                           asset_grid;
    Panel                                                         page = Panel::Inspector;
    std::array<std::wstring, static_cast<unsigned>(Field::Count)> fields;
    void set_transform_fields(scene::SceneObject const& value);
    std::optional<scene::SceneObject> object;
    int                               selection = no_selection;
    TransformTool                     transform_tool = TransformTool::Select;
    bool                              dirty = false, can_undo = false, can_redo = false, local = false, snap = false, gpu_timings = true;
    bool                              meters = false, assets_busy = false;
    bool                              project_open = false;
    std::wstring                      scene_name, project_name, status, timing, gpu_timing, sample_progress, fallback;
    platform::SystemLoad              system_load;
    renderer::FrameOptions            frame;
    renderer::PassTimings             timings;
    std::wstring                      provider;
    scene::EntityId                   active_camera_entity = 0, active_environment_entity = 0, active_sun_entity = 0;
    std::vector<DocumentTab>          document_tabs;
    ViewId                            active_view = 0;
    bool                              detached_document = false;
    LevelDocumentViewState            empty_level_view;
    assets::AssetDatabase             native_assets;
    assets::AssetId                   active_asset{};
    struct AssetInspectorView {
        AssetDocumentViewState                    contextual;
        std::weak_ptr<assets::ImageAsset const>   image_source;
        std::wstring                              image_dimensions;
        unsigned                                  image_width = 0, image_height = 0;
        std::weak_ptr<assets::AssetPayload const> composition_source;
        std::optional<scene::LevelDocument>       composition_graph;
    };
    std::unordered_map<assets::AssetId, AssetInspectorView, assets::AssetIdHash> asset_views;
    std::unordered_map<assets::AssetId, ui::TextureId, assets::AssetIdHash>      asset_thumbnails;
    std::unordered_map<ui::TextureId, assets::AssetId>                           thumbnail_assets;
    std::function<AssetPreviewStatus(assets::AssetId)>                           preview_lookup;
    ui::TextureId                                                                next_asset_thumbnail = 1ULL << 61;
    std::optional<std::vector<scene::ProjectReference>>                          project_references;
    assets::AssetId                                                              reference_asset{};
    float                                                                        reference_results_y = 0.F;
    std::vector<OutlinerRow>                                                     outliner;
    std::vector<scene::NativeLevelEntry>                                         project_levels;
    std::vector<std::filesystem::path>                                           content_mounts;
    std::vector<ContentAssetPath>                                                content_paths;
    std::filesystem::path                                                        content_folder;
    std::filesystem::path                                                        content_scanned_folder;
    bool                                                                         content_scanned_recursively = false;
    std::vector<std::pair<std::filesystem::path, DWORD>>                         content_disk_entries;
    std::vector<std::filesystem::path>                                           content_selection;
    assets::AssetId                                                              startup_level{};
    float                                                                        thumbnail_width = 132.0F;
    bool                                                                         content_sort_descending = false;
    ui::PointerDrag                                                              content_drag;
    std::filesystem::path                                                        content_drop;
    std::vector<AssetDropTarget>                                                 asset_drop_targets;
    std::vector<std::size_t>                                                     visible_objects, visible_logs;
    float                                                                        assets_y = 0, log_y = 0, menu_y = 0;
    std::wstring                                                                 asset_search, log_search, menu_search, log_subsystem;
    std::vector<core::LogRecord>                                                 logs;
    std::uint64_t                                                                log_sequence = 0;
    std::uint64_t                                                                log_clear_through = 0;
    std::uint64_t                                                                log_selected = 0;
    LogLevel                                                                     severity = All;
    std::optional<Edit>                                                          edit;
    std::optional<SliderEdit>                                                    slide;
    std::optional<scene::MaterialProperty>                                       reset_property;
    std::string                                                                  menu_id;
    std::vector<std::vector<MenuItem>>                                           menu_ancestors;
    std::string                                                                  pending_focus;
    std::string                                                                  menu_invoker;
    bool                                                                         menu_viewport_owner = false;
    bool                                                                         pending_viewport_focus = false;
    Box                                                                          menu_anchor{};
    bool                                                                         search_menu = false;
    std::vector<MenuItem>                                                        menu;
    std::optional<Modal>                                                         modal;
    std::optional<SettingsForm>                                                  settings;
    std::optional<ui::Point>                                                     splitter_start;
    WorkspacePreferences                                                         before_split;
};

// Define these after State is complete so clang-cl can check optional::emplace constraints.
inline Workspace::State::Modal::Modal() = default;
} // namespace tajs::editor
